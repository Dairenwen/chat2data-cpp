#include "mysqlDatabase.hpp"

#include "driverDetail.hpp"
#include "utils.hpp"

#include <mysql.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <type_traits>
#include <utility>

namespace chat2data
{
    namespace
    {
        using driverDetail::failed;
        // mysql_stmt_close 销毁预编译语句。mysql_free_result 释放结果或单独取得的列信息。
        using Statement = std::unique_ptr<MYSQL_STMT, decltype(&mysql_stmt_close)>;
        using Result = std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)>;
        using BindFlag = std::remove_pointer_t<decltype(MYSQL_BIND::is_null)>; // 去掉指针类型，得到 bool* 的底层类型 bool

        // 1. 全进程初始化客户端。2. 各使用线程登记。3. 线程退出时释放线程资源。
        bool clientReady()
        {
            struct Library
            {
                // 初始化整个进程共用的 MySQL 客户端库。
                int status = mysql_library_init(0, nullptr, nullptr);
                ~Library()
                {
                    // 成功初始化后，在进程退出时释放库占用的资源。
                    if (status == 0)
                        mysql_library_end();
                }
            };
            struct ClientThread
            {
                // 为当前使用 MySQL 的线程准备客户端内部状态。
                int status = mysql_thread_init();
                ~ClientThread()
                {
                    // 当前线程退出时释放它自己的 MySQL 状态。
                    if (status == 0)
                        mysql_thread_end();
                }
            };

            static const Library library; // 库初始化在进程内只做一次
            if (library.status != 0)
                return false;
            thread_local const ClientThread thread; // 线程初始化在每个使用线程只做一次
            return thread.status == 0;
        }

        template <typename Output = DriverStatus>
        Output connectionError(MYSQL *connection)
        {
            // 从连接取最近一次错误的编号和说明。
            return failed<Output>(static_cast<int>(mysql_errno(connection)), mysql_error(connection));
        }

        QueryResult statementError(MYSQL_STMT *statement)
        {
            // 从预编译语句取最近一次错误的编号和说明。
            return failed<QueryResult>(static_cast<int>(mysql_stmt_errno(statement)), mysql_stmt_error(statement));
        }

        // 判断是否为整形字段
        bool integerField(const MYSQL_FIELD &field)
        {
            return field.type == MYSQL_TYPE_TINY ||
                   field.type == MYSQL_TYPE_SHORT ||
                   field.type == MYSQL_TYPE_LONG ||
                   field.type == MYSQL_TYPE_LONGLONG ||
                   field.type == MYSQL_TYPE_INT24 ||
                   field.type == MYSQL_TYPE_YEAR;
        }

        // 判断是否为二进制字段
        bool binaryField(const MYSQL_FIELD &field)
        {
            switch (field.type)
            {
            case MYSQL_TYPE_BIT:
            case MYSQL_TYPE_GEOMETRY:
                return true;
            case MYSQL_TYPE_STRING:
            case MYSQL_TYPE_VARCHAR:
            case MYSQL_TYPE_VAR_STRING:
            case MYSQL_TYPE_TINY_BLOB:
            case MYSQL_TYPE_MEDIUM_BLOB:
            case MYSQL_TYPE_LONG_BLOB:
            case MYSQL_TYPE_BLOB:
                return field.charsetnr == 63; // MySQL 的 binary 字符集编号
            default:
                return false;
            }
        }

        // MySQL 字段的声明类型转化为项目中的列类型
        std::string fieldType(const MYSQL_FIELD &field)
        {
            if (integerField(field))
                return (field.flags & UNSIGNED_FLAG) ? "UNSIGNED INTEGER" : "INTEGER";
            if (field.type == MYSQL_TYPE_DOUBLE || field.type == MYSQL_TYPE_FLOAT)
                return "DOUBLE";
            if (field.type == MYSQL_TYPE_DECIMAL || field.type == MYSQL_TYPE_NEWDECIMAL)
                return "DECIMAL";
            if (binaryField(field))
                return "BLOB";
            switch (field.type)
            {
            case MYSQL_TYPE_NULL:
                return "NULL";
            case MYSQL_TYPE_DATE:
                return "DATE";
            case MYSQL_TYPE_TIME:
                return "TIME";
            case MYSQL_TYPE_DATETIME:
                return "DATETIME";
            case MYSQL_TYPE_TIMESTAMP:
                return "TIMESTAMP";
            case MYSQL_TYPE_JSON:
                return "JSON";
            default:
                return "TEXT";
            }
        }

        // 读取整数或者浮点数
        template <typename Number>
        CellValue readNumber(const char *data, unsigned long length)
        {
            Number number{};
            const auto *end = data + length;
            const auto parsed = std::from_chars(data, end, number);
            if (parsed.ec == std::errc{} && parsed.ptr == end)
                return number;                // 成功返回数字
            return std::string(data, length); // 失败返回字符串
        }

        // 例如 SELECT amount FROM invoice。DECIMAL 保留原始文本，避免小数末位丢失。
        CellValue readCell(const MYSQL_FIELD &field, const char *data, unsigned long length)
        {
            if (!data)
                return std::monostate{};
            if (binaryField(field))
            {
                const auto *bytes = reinterpret_cast<const std::uint8_t *>(data);
                return Blob(bytes, bytes + length); // 如果为二进制数据，直接构造 Blob
            }
            if (integerField(field))
            {
                if (field.flags & UNSIGNED_FLAG)
                    return readNumber<std::uint64_t>(data, length);
                return readNumber<std::int64_t>(data, length);
            }
            if (field.type == MYSQL_TYPE_DOUBLE || field.type == MYSQL_TYPE_FLOAT)
                return readNumber<double>(data, length);
            // 如果上面全部失败，则转换为字符串
            return std::string(data, length);
        }

        // 读取预编译的列名和类型
        void readColumnNames(QueryResult &result, const MYSQL_FIELD *fields, unsigned int count)
        {
            for (unsigned int i = 0; i < count; ++i)
            {
                result.columnNames.emplace_back(fields[i].name, fields[i].name_length);
                result.columnTypes.emplace_back(fieldType(fields[i]));
            }
        }

        struct InputValue
        {
            BindFlag isNull = false;  // 是否为空值
            unsigned long length = 0; // 绑定的值长度
            std::int64_t integer = 0; // 整数值
            signed char boolean = 0;  // 布尔值
            double decimal = 0;       // 浮点数值
        };

        // 例如 INSERT INTO student(name, age) VALUES (?, ?)。每个问号有自己的值和长度。
        // MYSQL_BIND 只保存地址，整数和布尔值存进 InputValue，字符串引用调用方传入的参数。
        void bindInput(MYSQL_BIND &bind, InputValue &storage, const PreparedParam &param)
        {
            bind.is_null = &storage.isNull;
            bind.length = &storage.length;
            // std::visit 访问 std::variant 的当前值，按类型把值存进 InputValue 并设置 MYSQL_BIND
            std::visit([&](const auto &value)
                       {
                            using Value = std::decay_t<decltype(value)>;// 去掉引用和 const，得到实际类型，方便判断
                            //下面的编译期分支，只有true的分支会被编译，其他分支不会被编译
                            if constexpr (std::is_same_v<Value, std::monostate>)
                            {
                                storage.isNull = true;
                                bind.buffer_type = MYSQL_TYPE_NULL;
                            }
                            else if constexpr (std::is_same_v<Value, std::string>)
                            {
                                storage.length = static_cast<unsigned long>(value.size());
                                bind.buffer_type = MYSQL_TYPE_STRING;
                                bind.buffer = const_cast<char *>(value.c_str()); // C API 只读取输入值
                            }
                            else if constexpr (std::is_same_v<Value, std::int64_t>)
                            {
                                storage.integer = value;
                                storage.length = sizeof(storage.integer);
                                bind.buffer_type = MYSQL_TYPE_LONGLONG;
                                bind.buffer = &storage.integer;
                            }
                            else if constexpr (std::is_same_v<Value, double>)
                            {
                                storage.decimal = value;
                                storage.length = sizeof(storage.decimal);
                                bind.buffer_type = MYSQL_TYPE_DOUBLE;
                                bind.buffer = &storage.decimal;
                            }
                            else // 布尔值，MySQL 没有专门的布尔类型，使用 TINYINT(1) 存储
                            {
                                storage.boolean = value ? 1 : 0;
                                storage.length = sizeof(storage.boolean);
                                bind.buffer_type = MYSQL_TYPE_TINY;
                                bind.buffer = &storage.boolean;
                            }
                            bind.buffer_length = storage.length; }, param);
        }

        struct OutputValue
        {
            std::array<char, 256> buffer{}; // 预分配小缓冲区，长文本按实际长度再取一次
            unsigned long length = 0;       // 取回的实际字节数
            BindFlag isNull = false;        // 是否为空值
            BindFlag truncated = false;     // 取回的值是否被截断
        };

        QueryResult readPreparedRows(MYSQL_STMT *statement, MYSQL_RES *metadata)
        {
            // 取得结果的列数和列定义，以便按列名和类型读取
            const auto count = mysql_num_fields(metadata);
            const auto *fields = mysql_fetch_fields(metadata);
            QueryResult result;
            readColumnNames(result, fields, count);

            // 例如 SELECT description FROM products。先用小缓冲区取值，长文本按实际长度再取一次。
            std::vector<OutputValue> values(count);
            std::vector<MYSQL_BIND> bindings(count);
            for (unsigned int i = 0; i < count; ++i)
            {
                auto &bind = bindings[i];
                auto &value = values[i];
                bind.buffer_type = binaryField(fields[i]) ? MYSQL_TYPE_BLOB : MYSQL_TYPE_STRING;
                bind.buffer = value.buffer.data();
                bind.buffer_length = value.buffer.size();
                bind.length = &value.length;
                bind.is_null = &value.isNull;
                bind.error = &value.truncated;
            }
            // 告诉 MySQL 应把每一列的值、长度和空值标记写到哪里
            if (mysql_stmt_bind_result(statement, bindings.data()) != 0)
                return statementError(statement);

            // 每次取一行。MYSQL_NO_DATA 表示已经读完，截断的列可在当前行补读
            for (int fetched = mysql_stmt_fetch(statement); fetched != MYSQL_NO_DATA; fetched = mysql_stmt_fetch(statement))
            {
                // 存在有列放不进缓冲区的情况，MYSQL_DATA_TRUNCATED 表示当前行有列被截断
                if (fetched != 0 && fetched != MYSQL_DATA_TRUNCATED)
                    return statementError(statement);
                auto &row = result.rows.emplace_back();
                row.reserve(count);
                for (unsigned int i = 0; i < count; ++i)
                {
                    const auto &value = values[i];
                    if (value.isNull)
                    {
                        row.emplace_back(std::monostate{});
                    }
                    else if (value.truncated || value.length > value.buffer.size())
                    {
                        // 这里单独来处理被截断的列，重新分配缓冲区以取回完整值
                        std::vector<char> full(value.length);
                        MYSQL_BIND column{};
                        column.buffer_type = bindings[i].buffer_type;
                        column.buffer = full.data();
                        column.buffer_length = static_cast<unsigned long>(full.size());
                        // 从当前行的第 i 列开头重新读取，取回完整的值。
                        if (mysql_stmt_fetch_column(statement, &column, i, 0) != 0)
                            return statementError(statement);
                        row.push_back(readCell(fields[i], full.data(), value.length));
                    }
                    else
                    {
                        row.push_back(readCell(fields[i], value.buffer.data(), value.length));
                    }
                }
            }
            return result;
        }

        // 执行预编译语句，返回结果集
        QueryResult executePrepared(MYSQL *connection, std::string_view sql, const PreparedParams &params, bool query)
        {
            std::vector<InputValue> values(params.size());
            std::vector<MYSQL_BIND> bindings(params.size());
            // 从当前连接创建预编译语句对象，离开作用域时关闭。
            const Statement statement(mysql_stmt_init(connection), mysql_stmt_close);
            auto *raw = statement.get();
            if (!raw)
                return connectionError<QueryResult>(connection);

            // 请服务器准备 SQL，例如 SELECT name FROM student WHERE id = ?。
            if (mysql_stmt_prepare(raw, sql.data(), static_cast<unsigned long>(sql.size())) != 0)
                return statementError(raw);
            // 读取实际占位符数量。SELECT '?' 中引号里的问号是文本。
            if (mysql_stmt_param_count(raw) != params.size())
                return failed<QueryResult>(driverDetail::InvalidInput, "MySQL 占位符数量与参数数量不同");
            // 用结果列数核对调用入口。SELECT 会返回列，普通 UPDATE 不返回列。
            if (query != (mysql_stmt_field_count(raw) > 0))
                return failed<QueryResult>(driverDetail::UnexpectedResult, "MySQL 语句与请求的结果类型不同");

            for (std::size_t i = 0; i < params.size(); ++i)
            {
                if (!driverDetail::validParam(params[i])) // 检查浮点数是否为有限值
                    return failed<QueryResult>(driverDetail::InvalidInput, "MySQL 小数参数须为有限值");
                const auto *text = std::get_if<std::string>(&params[i]); // 取文本参数的地址，检查长度是否超过 MySQL 的限制
                if (text && text->size() > std::numeric_limits<unsigned long>::max())
                    return failed<QueryResult>(driverDetail::InvalidInput, "MySQL 文本参数过长");
                bindInput(bindings[i], values[i], params[i]);
            }
            // 有参数时先把值绑定到问号。绑定成功后才执行语句。
            if ((!bindings.empty() && mysql_stmt_bind_param(raw, bindings.data()) != 0) || mysql_stmt_execute(raw) != 0)
                return statementError(raw);

            QueryResult result;
            if (query)
            {
                // 选择查询时，先取得列名和类型。读完后释放这份列信息
                const Result metadata(mysql_stmt_result_metadata(raw), mysql_free_result);
                result = metadata ? readPreparedRows(raw, metadata.get()) : statementError(raw);
            }
            else
            {
                // 读取本次预编译写入报告的影响行数
                result.affectedRows = mysql_stmt_affected_rows(raw);
            }
            // 释放语句持有的当前结果，准备读取下一份结果。
            if (mysql_stmt_free_result(raw) != 0 && result)
                return statementError(raw);

            // 例如 CALL get_grades() 可能有额外结果。推进到下一份并释放，返回 -1 时读完，当前只支持一分结果，当有多份结果时返回错误
            for (int next = mysql_stmt_next_result(raw); next != -1; next = mysql_stmt_next_result(raw))
            {
                if (next != 0 || mysql_stmt_free_result(raw) != 0)
                    return statementError(raw);
                if (result)
                    result = failed<QueryResult>(driverDetail::UnexpectedResult, "MySQL 返回多份结果");
            }
            return result;
        }

        // 直接读取结果集的行
        QueryResult readDirectRows(MYSQL *connection, MYSQL_RES *native)
        {
            // 从普通查询结果取得列数和列定义。
            const auto count = mysql_num_fields(native);
            const auto *fields = mysql_fetch_fields(native);
            QueryResult result;
            readColumnNames(result, fields, count);
            // 逐行读取值。返回空指针时，再检查连接错误以区分读完和读取失败。
            while (const auto values = mysql_fetch_row(native))
            {
                // 取当前行各列的实际字节数，文本或二进制包含 NUL 时也能完整读取。
                const auto *lengths = mysql_fetch_lengths(native);
                auto &row = result.rows.emplace_back();
                row.reserve(count);
                for (unsigned int i = 0; i < count; ++i)
                    row.push_back(readCell(fields[i], values[i], lengths[i]));
            }
            // 取行结束后检查错误码，区分读完与中途断线
            if (mysql_errno(connection) != 0)
                return connectionError<QueryResult>(connection);
            return result;
        }

        QueryResult executeDirect(MYSQL *connection, std::string_view sql, bool query)
        {
            // 按字节长度发送固定 SQL，例如 SELECT id FROM student。
            if (mysql_real_query(connection, sql.data(), static_cast<unsigned long>(sql.size())) != 0)
                return connectionError<QueryResult>(connection);

            QueryResult result;
            // 读取刚执行的语句返回的列数，用来判断是否需要读取结果集。
            const bool hasColumns = mysql_field_count(connection) != 0;
            {
                // 以逐行方式打开结果，离开作用域后释放。客户端无需再缓冲一份完整数据。
                const Result native(hasColumns ? mysql_use_result(connection) : nullptr, mysql_free_result);
                if (hasColumns && !native)
                    return connectionError<QueryResult>(connection);
                if (query != hasColumns)
                    result = failed<QueryResult>(driverDetail::UnexpectedResult, "MySQL 语句与请求的结果类型不同");
                else if (query)
                    result = readDirectRows(connection, native.get());
                // 例如 UPDATE student SET active = 1。读取这次写入报告的影响行数。
                else
                    result.affectedRows = mysql_affected_rows(connection);
            }
            // 推进到后续结果，例如 CALL get_grades() 返回的额外结果。-1 表示全部读完，目前只支持一份结果，当有多份结果时返回错误
            for (int next = mysql_next_result(connection); next != -1; next = mysql_next_result(connection))
            {
                if (next != 0)
                    return connectionError<QueryResult>(connection);
                // 有结果列时以逐行方式取得结果对象，再释放它，让连接可以执行下一条语句。
                if (mysql_field_count(connection) > 0)
                {
                    const Result extra(mysql_use_result(connection), mysql_free_result);
                    if (!extra)
                        return connectionError<QueryResult>(connection);
                }
                if (result)
                    result = failed<QueryResult>(driverDetail::UnexpectedResult, "MySQL 返回多份结果");
            }
            return result;
        }

        std::optional<std::string> asOptionalText(const CellValue &value)
        {
            const auto *text = std::get_if<std::string>(&value);
            return text ? std::optional<std::string>(*text) : std::nullopt;
        }

        std::optional<std::uint64_t> asOptionalCount(const CellValue &value)
        {
            if (const auto *count = std::get_if<std::uint64_t>(&value))
                return *count;
            if (const auto *count = std::get_if<std::int64_t>(&value))
                return static_cast<std::uint64_t>(*count);
            return std::nullopt;
        }

        DriverStatus mysqlOperation(MYSQL *connection, bool (*operation)(MYSQL *))
        {
            if (!connection)
                return failed<DriverStatus>(driverDetail::NotConnected, "MySQL 连接尚未打开");
            if (!clientReady())
                return failed<DriverStatus>(driverDetail::UnexpectedResult, "MySQL 客户端初始化失败");
            return operation(connection) == 0 ? DriverStatus{} : connectionError(connection);
        }
    }

    MySQLDatabase::MySQLDatabase(MySQLConfig config) : _config(std::move(config))
    {
    }

    void MySQLDatabase::CloseConnection::operator()(MYSQL *connection) const noexcept
    {
        // 关闭服务器连接并释放客户端连接对象。
        mysql_close(connection);
    }

    DriverStatus MySQLDatabase::connect()
    {
        if (_connection)
            return {};
        if (!_config.validConfig())
            return failed<DriverStatus>(driverDetail::InvalidInput, "MySQL 配置无效");
        if (!clientReady())
            return failed<DriverStatus>(driverDetail::UnexpectedResult, "MySQL 客户端初始化失败");

        // 创建客户端连接对象，此时尚未连接服务器
        std::unique_ptr<MYSQL, CloseConnection> connection(mysql_init(nullptr)); // 使用智能指针管理，防止异常或错误提前返回时泄漏资源
        auto *raw = connection.get();
        if (!raw)
            return failed<DriverStatus>(driverDetail::UnexpectedResult, "MySQL 无法分配连接");

        const std::array<mysql_ssl_mode, 5> tlsModes{SSL_MODE_DISABLED,
                                                     SSL_MODE_PREFERRED,
                                                     SSL_MODE_REQUIRED,
                                                     SSL_MODE_VERIFY_CA,
                                                     SSL_MODE_VERIFY_IDENTITY};
        const auto index = static_cast<std::size_t>(_config.tlsMode);
        if (index >= tlsModes.size())
            return failed<DriverStatus>(driverDetail::InvalidInput, "MySQL 加密模式无效");
        const unsigned int protocol = MYSQL_PROTOCOL_TCP;
        // 依次设置 TCP、建连超时、读取超时、写入超时、字符集、TLS 模式及可选的 CA 路径。
        if (mysql_options(raw, MYSQL_OPT_PROTOCOL, &protocol) != 0 ||
            mysql_options(raw, MYSQL_OPT_CONNECT_TIMEOUT, &_config.connectTimeoutSeconds) != 0 ||
            mysql_options(raw, MYSQL_OPT_READ_TIMEOUT, &_config.readTimeoutSeconds) != 0 ||
            mysql_options(raw, MYSQL_OPT_WRITE_TIMEOUT, &_config.writeTimeoutSeconds) != 0 ||
            mysql_options(raw, MYSQL_SET_CHARSET_NAME, _config.charset.c_str()) != 0 ||
            mysql_options(raw, MYSQL_OPT_SSL_MODE, &tlsModes[index]) != 0 ||
            (!_config.tlsCaFile.empty() && mysql_options(raw, MYSQL_OPT_SSL_CA, _config.tlsCaFile.c_str()) != 0))
            return connectionError(raw);

        // 用指定账号连接服务器并选中目标数据库。连接成功后才保存对象。
        if (!mysql_real_connect(raw, _config.host.c_str(), _config.username.c_str(), _config.password.c_str(), _config.database.c_str(), _config.port, nullptr, 0))
            return connectionError(raw);
        _connection = std::move(connection);
        return {};
    }

    DriverStatus MySQLDatabase::disconnect()
    {
        if (_connection && !clientReady())
            return failed<DriverStatus>(driverDetail::UnexpectedResult, "MySQL 客户端初始化失败");
        _connection.reset(); // 使用智能指针管理，离开作用域时自动释放连接对象
        return {};
    }

    DriverStatus MySQLDatabase::ping()
    {
        if (!_connection)
            return failed<DriverStatus>(driverDetail::NotConnected, "MySQL 连接尚未打开");
        if (!clientReady())
            return failed<DriverStatus>(driverDetail::UnexpectedResult, "MySQL 客户端初始化失败");
        // 向服务器发送存活检查。返回 0 表示当前连接可用
        return mysql_ping(_connection.get()) == 0 ? DriverStatus{} : connectionError(_connection.get());
    }

    QueryResult MySQLDatabase::executeQuery(std::string_view sql, const PreparedParams &params)
    {
        return execute(sql, params, true);
    }

    QueryResult MySQLDatabase::executeModify(std::string_view sql, const PreparedParams &params)
    {
        return execute(sql, params, false);
    }

    QueryResult MySQLDatabase::execute(std::string_view sql, const PreparedParams &params, bool query)
    {
        if (!_connection)
            return failed<QueryResult>(driverDetail::NotConnected, "MySQL 连接尚未打开");
        if (sql.empty() || sql.find('\0') != std::string_view::npos || sql.size() > std::numeric_limits<unsigned long>::max())
            return failed<QueryResult>(driverDetail::InvalidInput, "MySQL 语句为空、过长或包含 NUL");
        if (!clientReady())
            return failed<QueryResult>(driverDetail::UnexpectedResult, "MySQL 客户端初始化失败");

        // 例如 SELECT name FROM student。先读取连接的实际字符集，保证检查和服务器看到相同的引用边界。
        const std::string_view charset = mysql_character_set_name(_connection.get());
        if (charset != "utf8mb4" && charset != "utf8mb3" && charset != "utf8" &&
            charset != "ascii" && std::any_of(sql.begin(), sql.end(), [](unsigned char ch)
                                              { return ch >= 128; }))
            return failed<QueryResult>(driverDetail::SQLRejected, "当前字符集的非 ASCII 内容请用参数传入");

        // 例如 DELETE FROM orders WHERE id = ?。检查 SQL 后再发送，参数里的文本直接绑定为数据。
        const auto access = query ? SQLAccess::Read : SQLAccess::Write;
        if (const auto error = SQLValidator::Check(sql, SQLDialect::MySQL, access); !error.empty())
            return failed<QueryResult>(driverDetail::SQLRejected, std::string(error));

        // 例如 SELECT name FROM student WHERE id = ?，则返回预编译执行的结果，否则返回直接执行的结果
        if (!params.empty() || sql.find('?') != std::string_view::npos)
            return executePrepared(_connection.get(), sql, params, query);
        return executeDirect(_connection.get(), sql, query);
    }

    MetadataResult<std::vector<std::string>> MySQLDatabase::listTables()
    {
        auto result = executeQuery("SELECT TABLE_NAME FROM INFORMATION_SCHEMA.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_TYPE = 'BASE TABLE' ORDER BY TABLE_NAME");
        if (!result)
            return {{std::move(result.error)}, {}};

        MetadataResult<std::vector<std::string>> tables;
        for (const auto &row : result.rows)
            tables.value.push_back(std::get<std::string>(row[0]));
        return tables;
    }

    MetadataResult<TableInfo> MySQLDatabase::getTableStruct(std::string_view tableName)
    {
        if (!driverDetail::validIdentifier(tableName))
            return failed<MetadataResult<TableInfo>>(driverDetail::InvalidInput, "MySQL 表名无效");

        const PreparedParams params{std::string(tableName)};
        auto table = executeQuery("SELECT TABLE_NAME, TABLE_COMMENT FROM INFORMATION_SCHEMA.TABLES "
                                  "WHERE TABLE_SCHEMA = DATABASE() AND CAST(TABLE_NAME AS BINARY) = CAST(? AS BINARY) "
                                  "AND TABLE_TYPE = 'BASE TABLE'",
                                  params);
        if (!table)
            return {{std::move(table.error)}, {}};
        if (table.rows.empty())
            return failed<MetadataResult<TableInfo>>(driverDetail::MissingTable, "MySQL 表不存在");

        MetadataResult<TableInfo> result;
        result.value.name = std::get<std::string>(table.rowAt(0)[0]);
        result.value.comment = asOptionalText(table.rowAt(0)[1]);
        // 例如 CREATE TABLE grades (name VARCHAR(50) DEFAULT '匿名')，读取声明长度和默认值。
        auto columns = executeQuery("SELECT COLUMN_NAME, COLUMN_TYPE, IS_NULLABLE, COLUMN_DEFAULT, "
                                    "EXTRA, CHARACTER_MAXIMUM_LENGTH FROM INFORMATION_SCHEMA.COLUMNS "
                                    "WHERE TABLE_SCHEMA = DATABASE() AND CAST(TABLE_NAME AS BINARY) = CAST(? AS BINARY) "
                                    "ORDER BY ORDINAL_POSITION",
                                    params);
        if (!columns)
            return {{std::move(columns.error)}, {}};

        for (const auto &row : columns.rows)
        {
            auto &column = result.value.columns.emplace_back();
            column.name = std::get<std::string>(row[0]);
            column.type = std::get<std::string>(row[1]);
            column.nullable = std::get<std::string>(row[2]) == "YES";
            column.defaultValue = asOptionalText(row[3]);
            column.autoIncrement = std::get<std::string>(row[4]).find("auto_increment") != std::string::npos;
            column.declaredLength = asOptionalCount(row[5]);
        }

        // 例如 PRIMARY KEY (term, student_id)，按索引中的次序返回这两列。
        auto indexes = executeQuery("SELECT INDEX_NAME, NON_UNIQUE, COLUMN_NAME FROM INFORMATION_SCHEMA.STATISTICS "
                                    "WHERE TABLE_SCHEMA = DATABASE() AND CAST(TABLE_NAME AS BINARY) = CAST(? AS BINARY) "
                                    "ORDER BY INDEX_NAME, SEQ_IN_INDEX",
                                    params);
        if (!indexes)
            return {{std::move(indexes.error)}, {}};

        for (const auto &row : indexes.rows)
        {
            const auto &name = std::get<std::string>(row[0]);
            if (result.value.indexes.empty() || result.value.indexes.back().name != name)
                result.value.indexes.push_back({name, asOptionalCount(row[1]) == 0, {}});
            auto column = asOptionalText(row[2]);
            if (name == "PRIMARY" && column)
                result.value.primaryKey.push_back(*column);
            result.value.indexes.back().columns.push_back(std::move(column));
        }
        return result;
    }

    DriverStatus MySQLDatabase::beginTransaction()
    {
        // mysql_query 执行驱动固定的 START TRANSACTION，开启当前连接上的事务。
        return mysqlOperation(_connection.get(), [](MYSQL *connection)
                              { return mysql_query(connection, "START TRANSACTION") != 0; });
    }

    DriverStatus MySQLDatabase::commit()
    {
        // 提交当前连接的事务，效果等同于执行 COMMIT。
        return mysqlOperation(_connection.get(), mysql_commit);
    }

    DriverStatus MySQLDatabase::rollback()
    {
        // 撤销当前连接事务中的修改，效果等同于执行 ROLLBACK
        return mysqlOperation(_connection.get(), mysql_rollback);
    }

    std::string MySQLDatabase::quoteIdentifier(std::string_view name) const
    {
        // mysql使用反引号 ` 来引用标识符，避免与关键字冲突
        return driverDetail::quote(name, '`');
    }

    std::string MySQLDatabase::convertExcelTypeToSql(std::string_view excelType) const
    {
        if (excelType == "TEXT" || excelType == "BIGINT" || excelType == "DOUBLE" || excelType == "BOOLEAN" || excelType == "DATE")
            return std::string(excelType);
        throw std::invalid_argument("MySQL 不支持此 Excel 列类型");
    }
}

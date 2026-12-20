#include "sqliteDatabase.hpp"

#include "driverDetail.hpp"
#include "utils.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <limits>
#include <type_traits>
#include <utility>

namespace chat2data
{
    namespace
    {
        using driverDetail::failed;

        template <typename Result = DriverStatus>
        Result sqliteError(sqlite3 *connection, int code)
        {
            // 从连接取得最近一次 SQLite 错误的说明，和调用返回的错误码一起交给上层。
            return failed<Result>(code == SQLITE_CONSTRAINT ? sqlite3_extended_errcode(connection) : code, sqlite3_errmsg(connection));
        }

        // sqlite3_finalize 销毁已准备的语句，释放执行语句用到的资源。
        using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

        // 此函数用来判断sql语句是否只包含尾随的注释和空白字符，例如 SELECT 1; -- 备注。第一条语句结束后只接受空白和普通注释。
        bool hasOnlyTrailingTrivia(std::string_view tail)
        {
            while (!tail.empty())
            {
                if (std::isspace(static_cast<unsigned char>(tail.front())))
                {
                    tail.remove_prefix(1);
                }
                else if (tail.substr(0, 2) == "--")
                {
                    const auto end = tail.find('\n');
                    if (end == std::string_view::npos)
                        return true;
                    tail.remove_prefix(end + 1);
                }
                else if (tail.substr(0, 2) == "/*")
                {
                    const auto end = tail.find("*/", 2);
                    if (end == std::string_view::npos)
                        return false;
                    tail.remove_prefix(end + 2);
                }
                else
                {
                    return false;
                }
            }
            return true;
        }

        // 例如 INSERT INTO student(name, age) VALUES (?, ?)。文本直接引用参数列表中的字节。
        // 参数列表的生命周期覆盖整个 execute 调用，语句结束后才可以释放参数。
        int bindParam(sqlite3_stmt *statement, int index, const PreparedParam &param)
        {
            return std::visit([statement, index](const auto &value)
                              {
                                  using Value = std::decay_t<decltype(value)>;
                                  // 将空值绑定为 SQL NULL
                                  if constexpr (std::is_same_v<Value, std::monostate>)
                                      return sqlite3_bind_null(statement, index);
                                  // 按 64 位整数绑定，例如订单号。
                                  else if constexpr (std::is_same_v<Value, std::int64_t>)
                                      return sqlite3_bind_int64(statement, index, value);
                                  // 按双精度小数绑定，例如成绩。
                                  else if constexpr (std::is_same_v<Value, double>)
                                      return sqlite3_bind_double(statement, index, value);
                                  // 按字节数绑定 UTF-8 文本。SQLITE_STATIC 让 SQLite 直接引用现有字符串。
                                  else if constexpr (std::is_same_v<Value, std::string>)
                                      return sqlite3_bind_text64(statement, index, value.c_str(), value.size(), SQLITE_STATIC, SQLITE_UTF8);
                                  // SQLite 用整数 0 和 1 保存布尔值。
                                  else
                                      return sqlite3_bind_int(statement, index, value ? 1 : 0); },
                              param);
        }

        // 例如 SELECT NULL, '', X''，三列分别是空值、空文本和空二进制。
        CellValue readCell(sqlite3_stmt *statement, int index)
        {
            // 读取当前单元格的实际类型。同一列的不同数据行可以使用不同类型。
            switch (sqlite3_column_type(statement, index))
            {
            case SQLITE_INTEGER:
                // 按 64 位整数读出当前单元格。
                return static_cast<std::int64_t>(sqlite3_column_int64(statement, index));
            case SQLITE_FLOAT:
                // 按双精度小数读出当前单元格。
                return sqlite3_column_double(statement, index);
            case SQLITE_TEXT:
            {
                // 先取 UTF-8 文本地址，再取字节数，按长度复制到结果中。
                const auto *text = sqlite3_column_text(statement, index);
                const auto length = sqlite3_column_bytes(statement, index);
                return text ? std::string(reinterpret_cast<const char *>(text), length) : std::string{};
            }
            case SQLITE_BLOB:
            {
                // 先取二进制值的地址，再取字节数。按长度复制可保留其中的零字节。
                const auto *bytes = static_cast<const std::uint8_t *>(sqlite3_column_blob(statement, index));
                const auto length = sqlite3_column_bytes(statement, index);
                return length > 0 ? Blob(bytes, bytes + length) : Blob{};
            }
            default:
                return std::monostate{};
            }
        }

        // 只要执行了会修改数据库 schema（表、索引、视图、触发器、虚拟表的创建 / 删除 / 改表、ANALYZE、REINDEX）的语句，
        // 就把外部传入的一个 bool 标记置为 true，其余操作不处理，永远返回 SQLITE_OK。
        int noteSchemaChange(void *context, int action, const char *, const char *, const char *, const char *)
        {
            switch (action)
            {
            case SQLITE_CREATE_INDEX:
            case SQLITE_CREATE_TABLE:
            case SQLITE_CREATE_TEMP_INDEX:
            case SQLITE_CREATE_TEMP_TABLE:
            case SQLITE_CREATE_TEMP_TRIGGER:
            case SQLITE_CREATE_TEMP_VIEW:
            case SQLITE_CREATE_TRIGGER:
            case SQLITE_CREATE_VIEW:
            case SQLITE_CREATE_VTABLE:
            case SQLITE_DROP_INDEX:
            case SQLITE_DROP_TABLE:
            case SQLITE_DROP_TEMP_INDEX:
            case SQLITE_DROP_TEMP_TABLE:
            case SQLITE_DROP_TEMP_TRIGGER:
            case SQLITE_DROP_TEMP_VIEW:
            case SQLITE_DROP_TRIGGER:
            case SQLITE_DROP_VIEW:
            case SQLITE_DROP_VTABLE:
            case SQLITE_ALTER_TABLE:
            case SQLITE_ANALYZE:
            case SQLITE_REINDEX:
                *static_cast<bool *>(context) = true;
                break;
            }
            return SQLITE_OK;
        }

        std::optional<std::string> asOptionalText(const CellValue &value)
        {
            const auto *text = std::get_if<std::string>(&value);
            return text ? std::optional<std::string>(*text) : std::nullopt;
        }

        // 例如 CREATE TABLE authors (name VARCHAR(30))，这里记录声明的 30。
        std::optional<std::uint64_t> declaredTextLength(std::string type)
        {
            std::transform(type.begin(), type.end(), type.begin(), [](unsigned char character)
                           { return static_cast<char>(std::toupper(character)); });
            const auto open = type.find('(');
            const auto close = type.rfind(')');
            const auto base = type.substr(0, open);
            if (open == std::string::npos || close == std::string::npos || close <= open || base.find("INT") != std::string::npos || (base.find("CHAR") == std::string::npos && base.find("CLOB") == std::string::npos && base.find("TEXT") == std::string::npos))
                return std::nullopt;

            const auto start = type.find_first_not_of(" \t\r\n", open + 1);
            const auto end = type.find_last_not_of(" \t\r\n", close - 1);
            if (start >= close || start > end)
                return std::nullopt;
            const auto *last = type.data() + end + 1;
            std::uint64_t length = 0;
            const auto parsed = std::from_chars(type.data() + start, last, length);
            if (parsed.ec != std::errc{} || parsed.ptr != last)
                return std::nullopt;
            return length;
        }

        DriverStatus transaction(sqlite3 *connection, const char *sql)
        {
            if (!connection)
                return failed<DriverStatus>(driverDetail::NotConnected, "SQLite 连接尚未打开");
            // 直接执行驱动内的固定事务命令，例如 BEGIN、COMMIT 或 ROLLBACK。
            const auto code = sqlite3_exec(connection, sql, nullptr, nullptr, nullptr);
            return code == SQLITE_OK ? DriverStatus{} : sqliteError(connection, code);
        }
    }

    SQLiteDatabase::SQLiteDatabase(SQLiteConfig config) : _config(std::move(config))
    {
    }

    void SQLiteDatabase::CloseConnection::operator()(sqlite3 *connection) const noexcept
    {
        // 关闭数据库文件的连接并释放句柄。
        sqlite3_close(connection);
    }

    DriverStatus SQLiteDatabase::connect()
    {
        if (_connection)
            return {};

        // 1. 确认文件已经存在。2. 按指定模式打开。3. 核对实际模式并设置锁等待时间。
        // 读写模式下若底层只能只读，实际模式检查会直接报告这个问题。
        std::error_code fileError;
        if (!_config.validConfig() || !std::filesystem::is_regular_file(_config.path, fileError))
            return failed<DriverStatus>(driverDetail::InvalidInput, "SQLite 配置无效或路径不是现有文件");

        sqlite3 *raw = nullptr;
        const int flags = _config.readonly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE;
        // 按 flags 指定的只读或读写方式打开文件，并把连接句柄写入 raw。
        const auto code = sqlite3_open_v2(_config.path.c_str(), &raw, flags, nullptr);
        std::unique_ptr<sqlite3, CloseConnection> connection(raw);
        // 拿不到连接句柄时，根据返回码取得通用错误说明。
        if (code != SQLITE_OK)
            return raw ? sqliteError(raw, code) : failed<DriverStatus>(code, sqlite3_errstr(code));

        // 查询主数据库的实际只读状态，和请求的打开模式核对。
        if (sqlite3_db_readonly(raw, "main") != static_cast<int>(_config.readonly))
            return failed<DriverStatus>(SQLITE_READONLY, "SQLite 实际打开模式与请求不同");

        // 设置文件被锁住时最多等待多少毫秒再返回错误。
        const auto timeoutCode = sqlite3_busy_timeout(raw, _config.busyTimeoutMs);
        if (timeoutCode != SQLITE_OK)
            return sqliteError(raw, timeoutCode);

        // SELECT name FROM main.sqlite_schema LIMIT 1 会实际读文件，确认文件能作为数据库打开。
        _connection = std::move(connection);
        auto checked = executeQuery("SELECT name FROM main.sqlite_schema LIMIT 1");
        if (!checked)
        {
            _connection.reset();
            return {std::move(checked.error)};
        }
        return {};
    }

    DriverStatus SQLiteDatabase::disconnect()
    {
        _connection.reset();
        return {};
    }

    DriverStatus SQLiteDatabase::ping()
    {
        // sqlite没有专用的 ping 命令，执行一个简单查询来确认连接可用
        return {executeQuery("SELECT 1").error};
    }

    QueryResult SQLiteDatabase::executeQuery(std::string_view sql, const PreparedParams &params)
    {
        return execute(sql, params, true);
    }

    QueryResult SQLiteDatabase::executeModify(std::string_view sql, const PreparedParams &params)
    {
        return execute(sql, params, false);
    }

    QueryResult SQLiteDatabase::execute(std::string_view sql, const PreparedParams &params, bool query)
    {
        auto *connection = _connection.get();
        if (!connection)
            return failed<QueryResult>(driverDetail::NotConnected, "SQLite 连接尚未打开");
        if (sql.empty() || sql.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) || sql.find('\0') != std::string_view::npos)
            return failed<QueryResult>(driverDetail::InvalidInput, "SQLite 语句为空、过长或包含 NUL");

        // 准备语句之前先检查操作类型和语句范围，这里在驱动层执行安全检查，防止 SQL 注入，业务层只允许传入参数
        const auto access = query ? SQLAccess::Read : SQLAccess::Write;
        if (const auto error = SQLValidator::Check(sql, SQLDialect::SQLite, access); !error.empty())
            return failed<QueryResult>(driverDetail::SQLRejected, std::string(error));

        // 给写入语句装上回调，SQLite 准备语句时会报告它涉及的操作，用来区分建表和改行。
        bool schemaChange = false;
        const auto watchSchema = query ? SQLITE_OK : sqlite3_set_authorizer(connection, noteSchemaChange, &schemaChange);
        if (watchSchema != SQLITE_OK)
            return sqliteError<QueryResult>(connection, watchSchema);
        const auto clearAuthorizer = [query](sqlite3 *handle)
        {
            // 将回调设为空，撤销这次写入临时安装的监听。
            if (!query)
                sqlite3_set_authorizer(handle, nullptr, nullptr);
        };
        // 只在本次调用记录为结构变更。回调作用域负责撤销监听，连接所有权仍由 _connection 管理。
        const std::unique_ptr<sqlite3, decltype(clearAuthorizer)> authorizerScope(connection, clearAuthorizer);
        sqlite3_stmt *raw = nullptr;
        const char *tail = nullptr;
        // 准备第一条 SQL，例如 SELECT name FROM student WHERE id = ?。tail 指向剩下的文本。
        const auto prepareCode = sqlite3_prepare_v2(connection, sql.data(), static_cast<int>(sql.size()), &raw, &tail);
        // 让 Statement 在离开作用域时自动释放已准备的语句。
        const Statement statement(raw, sqlite3_finalize);
        if (prepareCode != SQLITE_OK)
            return sqliteError<QueryResult>(connection, prepareCode);
        if (!statement || !hasOnlyTrailingTrivia(sql.substr(static_cast<std::size_t>(tail - sql.data()))))
            return failed<QueryResult>(driverDetail::InvalidInput, "SQLite 试图执行多条语句或包含尾随非注释文本");

        // 对于按顺序写的问号，SQLite 返回的最大参数编号就是占位符数量。
        const auto parameterCount = sqlite3_bind_parameter_count(raw);
        if (static_cast<std::size_t>(parameterCount) != params.size())
            return failed<QueryResult>(driverDetail::InvalidInput, "SQLite 占位符数量与参数数量不同");
        for (int i = 0; i < parameterCount; ++i)
        {
            // 普通问号没有名称。命名参数和带编号的问号有名称，这里只接收普通问号。
            if (sqlite3_bind_parameter_name(raw, i + 1))
                return failed<QueryResult>(driverDetail::InvalidInput, "SQLite 参数请使用顺序问号");
            if (!driverDetail::validParam(params[i]))
                return failed<QueryResult>(driverDetail::InvalidInput, "SQLite 小数参数须为有限值");
            const auto code = bindParam(raw, i + 1, params[i]);
            if (code != SQLITE_OK)
                return sqliteError<QueryResult>(connection, code);
        }

        // 从语句取得结果列数，用来判断调用方选的是查询入口还是写入入口。
        const int columnCount = sqlite3_column_count(raw);
        if (query != (columnCount > 0))
            return failed<QueryResult>(driverDetail::UnexpectedResult, "SQLite 语句与请求的结果类型不同");

        // 记录连接自打开以来的总改动行数，执行完成后用它判断本次有没有改动。
        const auto changesBefore = sqlite3_total_changes64(connection);
        // 执行到首行或结束。例如 SELECT name FROM student WHERE id = -1 可能直接结束。
        auto code = sqlite3_step(raw);
        // 若执行了select，则code对应是 SQLITE_ROW，循环读取每一行数据。若执行了insert/update/delete，则code对应是SQLITE_DONE，直接返回
        if (code != SQLITE_ROW && code != SQLITE_DONE)
            return sqliteError<QueryResult>(connection, code);

        QueryResult result;
        // 执行后再取一次列数。SQLite 若自动重新准备了语句，以实际执行的列数为准。
        const int actualColumns = sqlite3_column_count(raw);
        // 把列名、列类型信息放进 QueryResult
        for (int i = 0; i < actualColumns; ++i)
        {
            // 读取第 i 列的输出名称，包括 SQL 在 AS 后指定的别名。
            const auto *name = sqlite3_column_name(raw, i);
            if (!name)
                return sqliteError<QueryResult>(connection, SQLITE_NOMEM);
            result.columnNames.emplace_back(name);
            // 读取列在建表时声明的类型。SELECT 1 之类的表达式可能没有声明类型。
            const auto *type = sqlite3_column_decltype(raw, i);
            result.columnTypes.emplace_back(type ? std::optional<std::string>(type) : std::nullopt);
        }
        while (code == SQLITE_ROW)
        {
            auto &row = result.rows.emplace_back();
            row.reserve(actualColumns);
            for (int i = 0; i < actualColumns; ++i)
                row.push_back(readCell(raw, i));
            // 读取连接的最近错误码，检查取文本或二进制值时是否因内存不足而失败。
            if (sqlite3_errcode(connection) == SQLITE_NOMEM)
                return sqliteError<QueryResult>(connection, SQLITE_NOMEM);
            // 继续执行到下一行，或在没有后续数据时结束。
            code = sqlite3_step(raw);
        }
        if (code != SQLITE_DONE)
            return sqliteError<QueryResult>(connection, code);
        // 先用累计改动判断本次有没有写入，再取当前语句直接改动的行数，避免把上次写入的计数带进本次结果。
        if (!query && !schemaChange && sqlite3_total_changes64(connection) != changesBefore)
            result.affectedRows = static_cast<std::uint64_t>(sqlite3_changes64(connection));
        return result;
    }

    MetadataResult<std::vector<std::string>> SQLiteDatabase::listTables()
    {
        auto result = executeQuery("SELECT name FROM main.sqlite_schema WHERE type = 'table' AND substr(name, 1, 7) <> 'sqlite_' ORDER BY name");
        if (!result)
            return {{std::move(result.error)}, {}};

        MetadataResult<std::vector<std::string>> tables;
        for (const auto &row : result.rows)
            tables.value.push_back(std::get<std::string>(row[0]));
        return tables;
    }

    MetadataResult<TableInfo> SQLiteDatabase::getTableStruct(std::string_view tableName)
    {
        if (!driverDetail::validIdentifier(tableName))
            return failed<MetadataResult<TableInfo>>(driverDetail::InvalidInput, "SQLite 表名无效");

        // 例如 PRAGMA main.table_xinfo('student')。用可绑定参数的表函数读取同一份列信息。
        const PreparedParams params{std::string(tableName)};
        auto table = executeQuery("SELECT name, wr, strict FROM pragma_table_list "
                                  "WHERE schema = 'main' AND name = ? COLLATE NOCASE "
                                  "AND type IN ('table', 'virtual', 'shadow')",
                                  params);
        if (!table)
            return {{std::move(table.error)}, {}};
        if (table.rows.empty())
            return failed<MetadataResult<TableInfo>>(driverDetail::MissingTable, "SQLite 表不存在");

        MetadataResult<TableInfo> result;
        result.value.name = std::get<std::string>(table.rowAt(0)[0]);
        const bool withoutRowid = std::get<std::int64_t>(table.rowAt(0)[1]) != 0;
        const bool strict = std::get<std::int64_t>(table.rowAt(0)[2]) != 0;
        auto columns = executeQuery("SELECT name, type, \"notnull\", dflt_value, pk, upper(type) = 'INTEGER' "
                                    "FROM pragma_table_xinfo(?, 'main') ORDER BY cid",
                                    params);
        if (!columns)
            return {{std::move(columns.error)}, {}};

        // 例如 CREATE UNIQUE INDEX by_buyer ON orders(buyer)。展开索引项并保留每个索引内的列序。
        auto indexes = executeQuery("SELECT name, \"unique\", origin FROM pragma_index_list(?, 'main') ORDER BY seq", params);
        if (!indexes)
            return {{std::move(indexes.error)}, {}};
        bool primaryKeyHasIndex = false;
        for (const auto &row : indexes.rows)
        {
            const auto &name = std::get<std::string>(row[0]);
            primaryKeyHasIndex |= std::get<std::string>(row[2]) == "pk";
            auto indexColumns = executeQuery("SELECT name FROM pragma_index_info(?, 'main') ORDER BY seqno", {name});
            if (!indexColumns)
                return {{std::move(indexColumns.error)}, {}};

            auto &index = result.value.indexes.emplace_back();
            index.name = name;
            index.unique = std::get<std::int64_t>(row[1]) != 0;
            for (const auto &indexRow : indexColumns.rows)
                index.columns.push_back(asOptionalText(indexRow[0]));
        }

        for (const auto &row : columns.rows)
        {
            auto &column = result.value.columns.emplace_back();
            column.name = std::get<std::string>(row[0]);
            column.type = std::get<std::string>(row[1]);
            column.defaultValue = asOptionalText(row[3]);
            column.declaredLength = declaredTextLength(column.type);
            const auto primaryPosition = std::get<std::int64_t>(row[4]);
            const bool rowidAlias = primaryPosition == 1 && !withoutRowid && !primaryKeyHasIndex && std::get<std::int64_t>(row[5]) != 0;
            column.nullable = std::get<std::int64_t>(row[2]) == 0 && !rowidAlias && !(primaryPosition > 0 && (withoutRowid || strict));
            if (primaryPosition > 0)
            {
                auto &key = result.value.primaryKey;
                if (key.size() < static_cast<std::size_t>(primaryPosition))
                    key.resize(primaryPosition);
                key[primaryPosition - 1] = column.name;
            }

            int autoIncrement = 0;
            // 从指定表的列定义中读取 AUTOINCREMENT 标记，其余列属性在前面已取得。
            const auto code = sqlite3_table_column_metadata(_connection.get(), "main", result.value.name.c_str(),
                                                            column.name.c_str(), nullptr, nullptr, nullptr, nullptr,
                                                            &autoIncrement);
            if (code == SQLITE_OK)
                column.autoIncrement = autoIncrement != 0;
        }
        return result;
    }

    DriverStatus SQLiteDatabase::beginTransaction()
    {
        return transaction(_connection.get(), "BEGIN");
    }

    DriverStatus SQLiteDatabase::commit()
    {
        return transaction(_connection.get(), "COMMIT");
    }

    DriverStatus SQLiteDatabase::rollback()
    {
        return transaction(_connection.get(), "ROLLBACK");
    }

    std::string SQLiteDatabase::quoteIdentifier(std::string_view name) const
    {
        // sqlite中使用双引号 " 来引用标识符，避免与关键字冲突
        return driverDetail::quote(name, '"');
    }

    std::string SQLiteDatabase::convertExcelTypeToSql(std::string_view excelType) const
    {
        if (excelType == "BIGINT" || excelType == "BOOLEAN")
            return "INTEGER";
        if (excelType == "DOUBLE")
            return "REAL";
        if (excelType == "TEXT" || excelType == "DATE")
            return "TEXT";
        throw std::invalid_argument("SQLite 不支持此 Excel 列类型");
    }
}

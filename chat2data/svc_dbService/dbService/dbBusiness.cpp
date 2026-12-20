#include "dbBusiness.hpp"

#include "BreezeLog.hpp"
#include "dbSql.hpp"

#include <algorithm>
#include <fstream>
#include <set>
#include <utility>

namespace chat2data
{
    namespace
    {
        using ExcelState = ExcelBatch::State;
        constexpr std::size_t kMaxSQLiteBytes = 10 * 1024 * 1024; // SQLite 原件的最大字节数，超过则拒绝导入
        constexpr std::size_t kMaxSQLBytes = 64 * 1024;           // SQL 语句的最大字节数，超过则拒绝执行

        // 判断是否为内部表，内部表包括sqlite_开头的表、DBManifest::kTablePrefix开头的表、DBConnMgr::kBackupTablePrefix开头的表以及
        // tbl_fileinfo、tbl_worksheet、tbl_user、tbl_session等表
        bool IsInternalTable(std::string_view table)
        {
            const auto name = Utils::ToAsciiLower(table);
            return name.compare(0, 7, "sqlite_") == 0 ||
                   name.compare(0, 7, DBManifest::kTablePrefix) == 0 ||
                   name.compare(0, 9, DBConnMgr::kBackupTablePrefix) == 0 ||
                   SQLValidator::oneOf(name, {"tbl_fileinfo", "tbl_worksheet", "tbl_user", "tbl_session"});
        }

        // 设置 MySQL 连接的读写超时，限制在指定的毫秒数以内
        void LimitTimeout(MySQLConfig &config, std::chrono::milliseconds timeout)
        {
            const auto seconds = static_cast<unsigned>((timeout.count() + 999) / 1000);
            config.readTimeoutSeconds = std::min(config.readTimeoutSeconds, seconds);
            config.writeTimeoutSeconds = std::min(config.writeTimeoutSeconds, seconds);
        }

        // 从表结构 schema里删掉名字为hidden这一列，同步清理主键、索引里依赖该列的信息
        void HideRowColumn(TableInfo &schema, const std::string &hidden)
        {
            if (hidden.empty())
                return;
            schema.columns.erase(std::remove_if(schema.columns.begin(), schema.columns.end(),
                                                [&](const auto &column)
                                                { return column.name == hidden; }),
                                 schema.columns.end());
            schema.primaryKey.erase(std::remove(schema.primaryKey.begin(), schema.primaryKey.end(), hidden), schema.primaryKey.end());
            schema.indexes.erase(std::remove_if(schema.indexes.begin(), schema.indexes.end(), [&](const auto &index)
                                                { return std::any_of(index.columns.begin(), index.columns.end(),
                                                                     [&](const auto &column)
                                                                     { return column && *column == hidden; }); }),
                                 schema.indexes.end());
        }

        // 将表结构 schema描述为一个 QueryResult，列名为Field、Type、Null、Key、Default、Extra
        QueryResult Describe(const TableInfo &schema)
        {
            QueryResult result;
            result.columnNames = {"Field", "Type", "Null", "Key", "Default", "Extra"}; // 设置结果集字段
            result.columnTypes.assign(result.columnNames.size(), std::string("TEXT"));
            for (const auto &column : schema.columns)
            {
                const bool primary = std::find(schema.primaryKey.begin(), schema.primaryKey.end(), column.name) != schema.primaryKey.end();
                result.rows.push_back({column.name, column.type, std::string(column.nullable ? "YES" : "NO"), std::string(primary ? "PRI" : ""),
                                       column.defaultValue ? CellValue{*column.defaultValue} : CellValue{}, std::string(column.autoIncrement.value_or(false) ? "auto_increment" : "")});
            }
            return result;
        }
    }

    // 一次数据库查询请求的访问上下文、鉴权句柄 + 资源持有器
    struct DBBusiness::Access
    {
        Access(DBBusiness &business, const DBContext &value, bool require_chat)
            : context(value), excel(context.connection == DBConnMgr::kExcelConnection),
              file_mutex(excel ? business.FileLock(context.file) : nullptr),
              file_guard(file_mutex ? std::unique_lock<bthread::Mutex>(*file_mutex) : std::unique_lock<bthread::Mutex>()),
              connection(excel ? business.ExcelConnection() : business._connections.Acquire(context.connection, context.user))
        {
            // excel为true时，必须提供文件ID和聊天会话ID；excel为false时，文件ID必须为空
            if (!excel)
            {
                if (!context.file.empty())
                    throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
                return;
            }
            if (context.file.empty() || (require_chat && context.chat.empty()))
                throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);

            // AI 调用边界提供已鉴权的聊天上下文；文件归属和物理表映射从元数据重新核对。
            file = business.ReadFile(context.file);
            if (!file || file->info.userId != context.user || file->info.status != "ready" || file->info.fileExt != "xlsx" || !file->info.fdfsFileId)
                throw Chat2DataException(ErrorCode::DB_FILE_UNAVAILABLE);
            batch = business._manifest.Find(context.file, *file->info.fdfsFileId);
            if (!batch || batch->user != context.user || batch->state != ExcelState::Complete)
                throw Chat2DataException(ErrorCode::DB_FILE_UNAVAILABLE);
        }

        DBResourceKey Key(const std::string &table) const
        {
            if (!excel)
                return {{}, {}, {}, {}, connection->type == DBType::SQLITE ? Utils::ToAsciiLower(table) : table};
            return {context.user, context.file, batch->source, context.chat, table};
        }

        std::string RowColumn(const std::string &table) const
        {
            if (!excel)
                return {};
            const auto accepted = std::find(file->tables.begin(), file->tables.end(), table);
            const auto recorded = std::find_if(batch->sheets.begin(), batch->sheets.end(),
                                               [&](const auto &sheet)
                                               { return sheet.table == table && !sheet.dropped; });
            if (accepted == file->tables.end() || recorded == batch->sheets.end())
                throw Chat2DataException(ErrorCode::DB_FILE_UNAVAILABLE);
            return recorded->row_column;
        }

        const DBContext &context;                    // 本次请求的已校验上下文
        bool excel;                                  // 是否通过内部默认连接访问 Excel
        std::shared_ptr<bthread::Mutex> file_mutex;  // 保持 Excel 文件锁的生命周期
        std::unique_lock<bthread::Mutex> file_guard; // 在连接操作锁之前获取的文件锁
        DBConnMgr::Lease connection;                 // 持有驱动物理连接的操作锁
        std::optional<DBFile> file;                  // Excel 文件元数据和允许访问的表
        std::optional<ExcelBatch> batch;             // 与已就绪原件对应的导入批次
    };

    struct DBBusiness::Target
    {
        IDatabase &database;    // 持有实际物理表的驱动。
        std::string actual;     // 原表名或工作副本名。
        TableInfo schema;       // 包含内部行序列的完整表结构。
        std::string row_column; // Excel 内部行序列，普通表为空。

        TableInfo Visible() const
        {
            auto visible = schema;
            HideRowColumn(visible, row_column);
            return visible;
        }

        // 执行分页查询，返回数据行
        QueryResult Read(std::uint32_t limit, std::uint64_t offset) const
        {
            // 1.从完整schema拿到全部列名，移除隐藏列row_column
            auto names = DBQueryUtils::ColumnNames(schema);
            names.erase(std::remove(names.begin(), names.end(), row_column), names.end());
            // 2.构造查询语句
            auto sql = "SELECT " + DBQueryUtils::QuoteColumns(database, names) + " FROM " + database.quoteIdentifier(actual);
            // 先选主键，再找全列非空的唯一索引，为分页提供稳定的顺序
            auto order = schema.primaryKey;
            if (order.empty())
            {
                // 没有主键：遍历索引，找【唯一索引、所有索引列都 NOT NULL】的索引
                for (const auto &index : schema.indexes)
                {
                    if (!index.unique)
                        continue;
                    for (const auto &part : index.columns)
                    {
                        const auto column = std::find_if(schema.columns.begin(), schema.columns.end(),
                                                         [&](const auto &candidate)
                                                         { return part && candidate.name == *part && !candidate.nullable; });
                        if (column == schema.columns.end())
                        {
                            order.clear();
                            break;
                        }
                        order.push_back(column->name);
                    }
                    if (!order.empty())
                        break;
                }
            }
            if (!order.empty())
                sql += " ORDER BY " + DBQueryUtils::QuoteColumns(database, order);
            sql += " LIMIT ? OFFSET ?";
            auto result = database.executeQuery(sql, {static_cast<std::int64_t>(limit), static_cast<std::int64_t>(offset)});
            DBDeadline::Check(result, ErrorCode::DB_QUERY_FAILED);
            return result;
        }
    };

    DBBusiness::DBBusiness(DBDriverCreator creator, DBFileDependencies files, const std::filesystem::path &state,
                           std::string node, MySQLConfig excel_config, int sqlite_busy_ms, DBLimits limits)
        : _files(std::move(files)), _limits(limits), _mysql_policy(excel_config), _sqlite_busy_ms(sqlite_busy_ms),
          _manifest(state), _connections(std::move(creator), state / "sqlite", std::move(node))
    {
        LimitTimeout(excel_config, _limits.execution_timeout);
        _mysql_policy.password.clear(); // Excel 默认连接不保存密码，避免泄露
        // 使用默认连接访问 Excel
        _connections.Connect({}, {}, {}, [&](auto &connection)
                             { _connections.Open(connection, std::make_shared<MySQLConfig>(std::move(excel_config))); }, true);
    }

    DBBusiness::~DBBusiness() = default;

    std::shared_ptr<bthread::Mutex> DBBusiness::FileLock(const std::string &file)
    {
        const std::lock_guard lock(_file_mutex);
        auto &entry = _file_locks[file];
        auto mutex = entry.lock();
        if (!mutex)
            entry = mutex = std::make_shared<bthread::Mutex>();
        if (_file_locks.size() > 128) // 若超过128个文件锁，清理已过期的锁，避免无限增长
        {
            for (auto it = _file_locks.begin(); it != _file_locks.end();)
                it = it->second.expired() ? _file_locks.erase(it) : std::next(it);
        }
        return mutex;
    }

    std::optional<DBFile> DBBusiness::ReadFile(const std::string &file) const
    {
        try
        {
            auto metadata = _files.read(file);
            if (metadata && metadata->info.fileId != file)
                return std::nullopt;
            return metadata;
        }
        catch (const std::exception &)
        {
            WRN("读取数据库文件元数据失败，文件 ID {}", file);
            throw Chat2DataException(ErrorCode::DB_DEPENDENCY_FAILED);
        }
    }

    DBConnMgr::Lease DBBusiness::ExcelConnection()
    {
        auto connection = _connections.Acquire(DBConnMgr::kExcelConnection, {}, true);
        // 默认连接会跨越 MySQL 的空闲断开。临时副本仍由各自的物理连接持有。
        if (!connection->database->ping())
            connection->database = connection->open_backup();
        return connection;
    }

    std::string DBBusiness::ConnectMySQL(const DBContext &context, MySQLConfig config)
    {
        config.charset = config.charset.empty() ? "utf8mb4" : config.charset;
        config.connectTimeoutSeconds = _mysql_policy.connectTimeoutSeconds;
        config.readTimeoutSeconds = _mysql_policy.readTimeoutSeconds;
        config.writeTimeoutSeconds = _mysql_policy.writeTimeoutSeconds;
        config.tlsMode = _mysql_policy.tlsMode;
        config.tlsCaFile = _mysql_policy.tlsCaFile;
        LimitTimeout(config, _limits.execution_timeout); // 限制 MySQL 连接的读写超时，避免长时间阻塞
        // 连接 MySQL 时禁止使用系统数据库 mysql、information_schema、performance_schema、sys，避免泄露敏感信息
        if (!config.validConfig() || SQLValidator::oneOf(Utils::ToAsciiLower(config.database), {"mysql", "information_schema", "performance_schema", "sys"}))
            throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
        return _connections.Connect(context.user, context.session, {}, [&](auto &connection)
                                    { _connections.Open(connection, std::make_shared<MySQLConfig>(std::move(config))); });
    }

    std::string DBBusiness::ConnectSQLite(const DBContext &context, bool readonly)
    {
        return _connections.Connect(context.user, context.session, Utils::ToAsciiLower(context.file), [&](auto &connection)
                                    {
                                        // 获得 SQLite 原件的 FastDFS ID
                                        connection.source = _files.locate_sqlite(context.request, context.session, context.user, context.file);
                                        connection.readonly = readonly;
                                        std::string bytes;
                                        // 下载原件并检查 SQLite 文件头，限制最大字节数，避免导入恶意文件
                                        if (!Utils::IsCompleteFastDfsId(connection.source) || !_files.download(connection.source, bytes))
                                        {
                                            WRN("下载 SQLite 原件失败，请求 ID {}，文件 ID {}", context.request, context.file);
                                            throw Chat2DataException(ErrorCode::DB_SQLITE_DOWNLOAD_FAILED);
                                        }
                                        if (bytes.size() < 16 || bytes.size() > kMaxSQLiteBytes ||
                                            bytes.compare(0, 16, "SQLite format 3\0", 16) != 0)
                                        {
                                            WRN("SQLite 原件大小或文件头校验失败，请求 ID {}，文件 ID {}", context.request, context.file);
                                            throw Chat2DataException(ErrorCode::DB_SQLITE_DOWNLOAD_FAILED);
                                        }
                                        // 创建 SQLite 配置并写入临时文件，后续副本使用相同的配置打开
                                        auto config = std::make_shared<SQLiteConfig>();
                                        config->path = (connection.directory / "database.db").string();
                                        config->readonly = readonly;
                                        config->busyTimeoutMs = _sqlite_busy_ms;
                                        std::ofstream output(config->path, std::ios::binary);
                                        output.write(bytes.data(), bytes.size());
                                        output.close();
                                        if (!output)
                                        {
                                            ERR("保存 SQLite 副本失败，请求 ID {}，文件 ID {}，连接 ID {}",
                                                context.request, context.file, connection.id);
                                            throw Chat2DataException(ErrorCode::DB_SQLITE_DOWNLOAD_FAILED);
                                        }
                                        _connections.Open(connection, std::move(config)); });
    }

    std::vector<std::string> DBBusiness::ListTables(DBConnMgr::Connection &connection)
    {
        auto &database = *connection.database;
        auto result = database.listTables();
        DBDeadline::Check(result, ErrorCode::DB_QUERY_FAILED);
        if (connection.type == DBType::SQLITE)
        {
            // SQLite 上传件可能包含虚拟表及其影子表。只开放常规用户表。
            const auto tables = database.executeQuery("SELECT name FROM pragma_table_list WHERE schema='main' AND type='table'");
            DBDeadline::Check(tables, ErrorCode::DB_QUERY_FAILED);
            std::set<std::string> ordinary;
            for (const auto &row : tables.rows)
                ordinary.insert(std::get<std::string>(row.front()));
            // 不在 ordinary 集合里的表名被认为是虚拟表或影子表，过滤掉
            result.value.erase(std::remove_if(result.value.begin(), result.value.end(),
                                              [&](const auto &name)
                                              { return ordinary.count(name) == 0; }),
                               result.value.end());
        }
        result.value.erase(std::remove_if(result.value.begin(), result.value.end(), IsInternalTable), result.value.end());
        return result.value;
    }

    std::vector<std::string> DBBusiness::ListTables(const DBContext &context)
    {
        auto connection = _connections.Acquire(context.connection, context.user);
        const DBDeadline timer(_limits.execution_timeout);
        auto tables = ListTables(*connection);
        timer.Check();
        return tables;
    }

    DBBusiness::Target DBBusiness::ReadTarget(Access &access, const std::string &table, bool original)
    {
        // 若original为false，则优先使用已有副本。若original为true，则只使用原表
        const auto hidden = access.RowColumn(table);
        const auto key = access.Key(table);
        const auto found = access.connection->backups.find(key);
        if (!original && found != access.connection->backups.end())
        {
            if (!found->second.usable)
                throw Chat2DataException(ErrorCode::DB_BACKUP_FAILED);
            // 若已有副本，则直接返回副本的驱动、表名和结构，隐藏内部行序列列
            return {*found->second.database, found->second.table, found->second.schema, hidden};
        }
        auto actual = table;
        if (!access.excel)
        {
            const auto names = ListTables(*access.connection);
            const auto sqlite = access.connection->type == DBType::SQLITE;
            const auto match = std::find_if(names.begin(), names.end(), [&](const auto &name)
                                            { return (sqlite ? Utils::ToAsciiLower(name) : name) == key.table; });
            if (match == names.end())
                throw Chat2DataException(ErrorCode::DB_FILE_UNAVAILABLE);
            // SQLite 按不区分 ASCII 大小写的规则匹配，创建副本时使用目录中的表名
            actual = *match;
        }
        auto &database = *access.connection->database;
        auto schema = database.getTableStruct(actual);
        DBDeadline::Check(schema, ErrorCode::DB_QUERY_FAILED);
        return {database, std::move(actual), std::move(schema.value), hidden};
    }

    DBPage DBBusiness::GetTableData(const DBContext &context, const std::string &table, bool original, std::uint32_t page, std::uint32_t size)
    {
        page = page == 0 ? 1 : page;
        size = size == 0 ? 50 : size;
        if (size > 100)
            throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
        // 构造access对象，获取数据库连接和Excel文件锁，确保在函数返回前资源被正确释放
        Access access(*this, context, !original);
        const DBDeadline timer(_limits.execution_timeout);
        // 计数、列结构和数据页共同使用本次选定的原表或工作副本
        const auto target = ReadTarget(access, table, original);
        const auto query = target.database.executeQuery("SELECT COUNT(*) FROM " + target.database.quoteIdentifier(target.actual));
        DBDeadline::Check(query, ErrorCode::DB_QUERY_FAILED);
        const auto count = DBQueryUtils::ReadCount(query.rows.at(0).at(0));
        const auto pages = std::max<std::uint64_t>(1, count / size + (count % size != 0));
        if (page > pages)
            throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
        // 分页读取数据行
        auto rows = target.Read(size, static_cast<std::uint64_t>(page - 1) * size);
        timer.Check();
        return {target.Visible(), std::move(rows), count, pages, page, size};
    }

    TableInfo DBBusiness::GetTableStruct(const DBContext &context, const std::string &table, bool original, chat2Data::GetTableStructResult *planning)
    {
        Access access(*this, context, true);
        const DBDeadline timer(_limits.execution_timeout);
        const auto target = ReadTarget(access, table, original);
        auto schema = target.Visible();
        if (planning && access.connection->type == DBType::SQLITE)
        {
            auto &db = target.database;
            const auto count = db.executeQuery("SELECT COUNT(*) FROM " + db.quoteIdentifier(target.actual));
            DBDeadline::Check(count, ErrorCode::DB_QUERY_FAILED);
            planning->set_row_count(DBQueryUtils::ReadCount(count.rows.at(0).at(0)));
            // 外键指向原件的父表。只读取普通表的单列整数主键，不拼接未引用的标识符。
            const auto refs = db.executeQuery(R"(SELECT "from","table","to" FROM pragma_foreign_key_list(?, 'main')
                GROUP BY id HAVING COUNT(*)=1 LIMIT 16)", {schema.name});
            DBDeadline::Check(refs, ErrorCode::DB_QUERY_FAILED);
            for (const auto &ref : refs.rows)
            {
                const auto &parent = std::get<std::string>(ref[1]);
                if (IsInternalTable(parent))
                    continue;
                const auto pk = db.executeQuery(R"(SELECT name, type FROM pragma_table_xinfo(?, 'main') WHERE pk>0
                    AND EXISTS (SELECT 1 FROM pragma_table_list WHERE schema='main' AND type='table' AND name=? COLLATE NOCASE))", {parent, parent});
                if (!pk || pk.rows.size() != 1 || Utils::ToAsciiLower(std::get<std::string>(pk.rows[0][1])) != "integer")
                    continue;
                const auto &key = std::get<std::string>(pk.rows[0][0]);
                if (const auto *to = std::get_if<std::string>(&ref[2]); to && Utils::ToAsciiLower(*to) != Utils::ToAsciiLower(key))
                    continue;
                const auto ids = db.executeQuery("SELECT " + db.quoteIdentifier(key) + " FROM main." + db.quoteIdentifier(parent) + " LIMIT 101");
                if (!ids || !std::all_of(ids.rows.begin(), ids.rows.end(), [](const auto &row) { return std::holds_alternative<std::int64_t>(row[0]); }))
                    continue;
                auto *field = planning->add_references();
                field->set_column(std::get<std::string>(ref[0]));
                field->set_parent_table(parent);
                field->set_parent_column(key);
                field->set_complete(ids.rows.size() <= 100);
                for (const auto &row : ids.rows)
                    if (field->keys_size() < 100)
                        field->add_keys(std::get<std::int64_t>(row[0]));
            }
        }
        timer.Check();
        return schema;
    }

    QueryResult DBBusiness::GetSampleData(const DBContext &context, const std::string &table, bool original, std::uint32_t limit)
    {
        limit = limit == 0 ? 5 : limit;
        if (limit > _limits.sample_rows)
            throw Chat2DataException(ErrorCode::DB_RESULT_LIMIT);
        Access access(*this, context, true);
        const DBDeadline timer(_limits.execution_timeout);
        auto result = ReadTarget(access, table, original).Read(limit, 0);
        timer.Check();
        return result;
    }

    DBExecution DBBusiness::ExecuteSQL(const DBContext &context, std::string_view sql, const PreparedParams &params)
    {
        // 1. 校验 SQL 和请求上下文，按连接类型解析语句并确定目标表。
        if (sql.empty() || sql.size() > kMaxSQLBytes)
            throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
        Access access(*this, context, true); // 为true表示需要聊天上下文
        const auto dialect = access.connection->type == DBType::MYSQL ? SQLDialect::MySQL : SQLDialect::SQLite;
        const DBSql statement(sql, dialect); // 根据不同类型的数据库，使用不同的SQL方言解析SQL语句
        const auto &table = statement.Table();

        // 2. 查询优先读取当前范围内已有的副本；没有副本时读取原表，并校验改写后的查询。
        if (statement.Operation() != DBSql::Kind::Write)
        {
            const DBDeadline timer(_limits.execution_timeout);
            const auto target = ReadTarget(access, table, false);
            const auto visible = target.Visible();
            const auto rewritten = statement.Bind(target.database, visible, target.actual, _limits.query_rows, params.size());
            if (DBSql(rewritten, dialect).Table() != target.actual)
                throw Chat2DataException(ErrorCode::DB_SQL_REJECTED);
            // 判断是否为Describe操作，如果是则调用Describe函数获取表结构，否则执行查询
            auto result = statement.Operation() == DBSql::Kind::Describe ? Describe(visible) : target.database.executeQuery(rewritten, params);
            DBDeadline::Check(result, ErrorCode::DB_SQL_FAILED);
            timer.Check();
            if (result.rows.size() > _limits.query_rows)
                throw Chat2DataException(ErrorCode::DB_RESULT_LIMIT);
            return {true, std::move(result)};
        }

        // 3. 写操作拒绝只读连接，并按连接或 Excel 聊天范围查找对应表的工作副本。
        if (access.connection->readonly)
            throw Chat2DataException(ErrorCode::DB_READONLY);
        const auto key = access.Key(table);
        auto &copies = access.connection->backups;
        auto found = copies.find(key);
        const bool new_copy = found == copies.end(); // 没有找到副本则从原表中创建副本
        bool transaction = false;

        // 4. 首次写入时从原表创建副本；随后改写目标表名，在副本事务中执行并提交。
        try
        {
            const DBDeadline timer(_limits.execution_timeout);
            const auto target = ReadTarget(access, table, false);
            const auto visible = target.Visible();
            auto rewritten = statement.Bind(target.database, visible, target.actual, _limits.query_rows, params.size());
            if (new_copy)
            {
                // 先解析和授权，再复制原表。副本创建失败时由独占的物理连接回收
                auto backup = access.connection->CreateBackup(target.actual, target.schema);
                rewritten = statement.Bind(*backup.database, visible, backup.table, _limits.query_rows, params.size());
                found = copies.emplace(key, std::move(backup)).first;
            }
            auto &backup = found->second;
            if (DBSql(rewritten, dialect).Table() != backup.table)
                throw Chat2DataException(ErrorCode::DB_SQL_REJECTED);
            auto &database = *backup.database;
            // 以单轮事务执行写入，影响行数和时间均通过检查后才提交。
            DBDeadline::Check(database.beginTransaction(), ErrorCode::DB_SQL_FAILED);
            transaction = true;
            auto result = database.executeModify(rewritten, params);
            DBDeadline::Check(result, ErrorCode::DB_SQL_FAILED);
            if (result.affectedRows > _limits.write_rows)
                throw Chat2DataException(ErrorCode::DB_RESULT_LIMIT);
            timer.Check();
            DBDeadline::Check(database.commit(), ErrorCode::DB_SQL_FAILED);
            // 首次操作未影响任何行时，释放本次副本，后续仍可直接读取原表。
            if (new_copy && result.affectedRows == 0)
                copies.erase(found);
            return {false, std::move(result)};
        }
        catch (...)
        {
            // 5. 出错时回滚本轮操作；保留已有副本，移除本次新建的副本
            if (transaction && !found->second.database->rollback())
            {
                auto &database = *found->second.database;
                // SQLite 中断写入时可能已经回滚。用空事务确认连接恢复至可用状态。
                found->second.usable = access.connection->type == DBType::SQLITE && database.beginTransaction() && database.rollback();
            }
            if (new_copy && found != copies.end())
                copies.erase(found);
            throw;
        }
    }

    std::vector<std::string> DBBusiness::GetConnTempTables(const DBContext &context)
    {
        Access access(*this, context, true);
        std::vector<std::string> tables;
        for (const auto &copy : access.connection->backups)
        {
            const auto &key = copy.first;
            if (key == access.Key(key.table))
                tables.push_back(copy.second.schema.name);
        }
        return tables;
    }
}

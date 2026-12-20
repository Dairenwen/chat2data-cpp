#include "dbConnMgr.hpp"

#include "BreezeLog.hpp"
#include "dbSql.hpp"
#include <set>
#include "utils.hpp"

#include <algorithm>
#include <sqlite3.h>
#include <sys/stat.h>
#include <utility>

namespace chat2data
{
    using Clock = std::chrono::steady_clock;

    namespace
    {
        thread_local auto deadline = Clock::time_point::max();

        int InterruptExpired(void *)
        {
            return Clock::now() >= deadline;
        }

        int ConfigureSQLite(sqlite3 *database, char **, const sqlite3_api_routines *)
        {
            sqlite3_progress_handler(database, 1000, InterruptExpired, nullptr);
            const auto rc = sqlite3_db_config(database, SQLITE_DBCONFIG_ENABLE_FKEY, 1, nullptr);
            if (rc != SQLITE_OK)
                return rc;
            return sqlite3_db_config(database, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr);
        }
    }

    void DBDeadline::Check(const DriverStatus &status, ErrorCode code)
    {
        if (status)
            return;
        const auto error = Clock::now() >= deadline ? ErrorCode::DB_TIMEOUT : code;
        WRN("数据库驱动操作失败，业务错误码 {}，驱动错误码 {}", static_cast<int>(error), status.error->code);
        const auto driver = status.error->code;
        if (error == ErrorCode::DB_SQL_FAILED)
        {
            switch (driver)
            {
            case SQLITE_CONSTRAINT_FOREIGNKEY:
            case 1452:
                throw Chat2DataException(error, ErrorDetail::ForeignKey);
            case SQLITE_CONSTRAINT_UNIQUE:
            case SQLITE_CONSTRAINT_PRIMARYKEY:
            case 1062:
                throw Chat2DataException(error, ErrorDetail::Duplicate);
            case SQLITE_CONSTRAINT_NOTNULL:
            case 1048:
            case 1364:
                throw Chat2DataException(error, ErrorDetail::Required);
            case SQLITE_CONSTRAINT_CHECK:
            case 3819:
                throw Chat2DataException(error, ErrorDetail::Check);
            }
        }
        if (error == ErrorCode::DB_BACKUP_FAILED && (driver == 1142 || driver == 1044))
            throw Chat2DataException(error, ErrorDetail::Permission);
        throw Chat2DataException(error);
    }

    void DBDeadline::InstallSQLiteBudget()
    {
        static std::once_flag once;
        std::call_once(once, []
                       {
                        if (sqlite3_auto_extension(reinterpret_cast<void (*)()>(ConfigureSQLite)) != SQLITE_OK)
                            throw Chat2DataException(ErrorCode::DB_SERVER_START_FAILED); });
    }

    DBDeadline::DBDeadline(std::chrono::milliseconds timeout) : _previous(deadline)
    {
        deadline = std::min(deadline, Clock::now() + timeout);
    }

    DBDeadline::~DBDeadline()
    {
        deadline = _previous;
    }

    void DBDeadline::Check() const
    {
        if (Clock::now() >= deadline)
            throw Chat2DataException(ErrorCode::DB_TIMEOUT);
    }

    DBConnMgr::Lease::Lease(const DBConnMgr &manager, std::shared_ptr<Connection> connection)
        : _connection(std::move(connection)), _lock(_connection->operation)
    {
        const std::lock_guard lock(manager._mutex);
        if (_connection->state != Connection::State::Ready)
            throw Chat2DataException(ErrorCode::DB_CONNECTION_UNAVAILABLE);
    }

    DBConnMgr::Lease::~Lease()
    {
        if (_connection)
            _connection->last_used = Clock::now();
    }

    DBConnMgr::DBConnMgr(DBDriverCreator creator, std::filesystem::path copies, std::string node)
        : _create(std::move(creator)), _copies(std::move(copies)), _node(std::move(node))
    {
        DBDeadline::InstallSQLiteBudget();            // 安装 SQLite 中断处理器，避免长时间阻塞
        std::filesystem::create_directories(_copies); // 创建 SQLite 副本目录，若已存在则忽略
    }

    DBConnMgr::~DBConnMgr()
    {
        Shutdown();
    }

    std::string DBConnMgr::Connect(std::string user, std::string session, std::string file, const std::function<void(Connection &)> &prepare, bool internal)
    {
        auto connection = std::make_shared<Connection>();
        // 判断是否为内部连接，普通连接生成随机ID
        connection->id = internal ? DBConnMgr::kExcelConnection : Utils::GenerateSecureId();
        connection->user = std::move(user);
        connection->session = std::move(session);
        connection->file = std::move(file);
        connection->node = _node;
        connection->created_ms = Utils::NowMs();

        // 先公布占用，再进行下游定位和物理建连。其他请求只能取得就绪连接。
        std::unique_lock operation(connection->operation);
        {
            const std::lock_guard lock(_mutex);
            if (!_connections.emplace(connection->id, connection).second)
                throw Chat2DataException(ErrorCode::DB_CONNECTION_FAILED);
        }

        try
        {
            // SQLite 连接需要占用本地目录，MySQL 连接不需要
            if (!connection->file.empty())
            {
                // 在 _copies 目录下创建 conn-<id> 目录
                auto directory = _copies / ("conn-" + connection->id);
                if (mkdir(directory.c_str(), 0700) != 0)
                    throw Chat2DataException(ErrorCode::DB_CONNECTION_FAILED);
                connection->directory = std::move(directory);
            }
            // 准备期间可能收到关闭请求，只有仍处于建连状态时才发布为就绪。
            prepare(*connection);
            const std::lock_guard lock(_mutex);
            if (connection->state != Connection::State::Connecting)
                throw Chat2DataException(ErrorCode::DB_CONNECTION_UNAVAILABLE);
            connection->last_used = Clock::now();
            connection->state = Connection::State::Ready;
        }
        catch (...)
        {
            {
                const std::lock_guard lock(_mutex);
                connection->state = Connection::State::Closing;
            }
            operation.unlock();
            Close(connection);
            throw;
        }
        return connection->id;
    }

    void DBConnMgr::Open(Connection &connection, std::shared_ptr<const DBConfig> config)
    {
        connection.type = config->getType();
        // 后续副本需要相同的账号、数据库和连接规则。配置仅用于建立物理连接。
        connection.open_backup = [create = _create, config = std::move(config)]
        {
            auto driver = create(*config);
            if (!driver)
                throw Chat2DataException(ErrorCode::DB_CONNECTION_FAILED);
            DBDeadline::Check(driver->connect(), ErrorCode::DB_CONNECTION_FAILED);
            return driver;
        };
        connection.database = connection.open_backup();
    }

    // 查找指定连接 ID 的连接，若不存在或归属不符则抛出异常
    std::shared_ptr<DBConnMgr::Connection> DBConnMgr::Find(const std::string &id, const std::string &user, bool internal) const
    {
        const std::lock_guard lock(_mutex);
        const auto found = _connections.find(id);
        if (found == _connections.end() || found->second->user != user || (id == DBConnMgr::kExcelConnection && !internal))
            throw Chat2DataException(ErrorCode::DB_CONNECTION_UNAVAILABLE);
        return found->second;
    }

    DBConnMgr::Lease DBConnMgr::Acquire(const std::string &id, const std::string &user, bool internal) const
    {
        return Lease(*this, Find(id, user, internal));
    }

    bool DBConnMgr::Close(const std::shared_ptr<Connection> &connection)
    {
        {
            const std::lock_guard lock(_mutex);
            connection->state = Connection::State::Closing;
        }
        // 标记后再等待正在运行的操作。其他等待者只会看到关闭状态。
        const std::lock_guard operation(connection->operation);
        // 依次释放工作副本、原表连接和本地文件。失败时保留登记供下次回收。
        bool complete = true;
        for (auto it = connection->backups.begin(); it != connection->backups.end();)
        {
            if (it->second.database->disconnect())
                it = connection->backups.erase(it);
            else
            {
                complete = false;
                ++it;
            }
        }
        if (complete && connection->database)
        {
            complete = static_cast<bool>(connection->database->disconnect());
            if (complete)
                connection->database.reset();
        }
        if (complete && !connection->directory.empty())
        {
            std::error_code error;
            std::filesystem::remove_all(connection->directory, error);
            complete = !error;
        }
        if (complete)
        {
            const std::lock_guard lock(_mutex);
            _connections.erase(connection->id);
        }
        else
            WRN("数据库连接资源待清理，连接 ID {}", connection->id);
        return complete;
    }

    void DBConnMgr::Disconnect(const std::string &id, const std::string &user)
    {
        // 关闭制定用户的连接，若连接不存在或归属不符则抛出异常
        if (!Close(Find(id, user, false)))
            throw Chat2DataException(ErrorCode::DB_CLEANUP_FAILED);
    }

    // 获取当前连接的快照，避免在遍历时持有锁
    std::vector<std::shared_ptr<DBConnMgr::Connection>> DBConnMgr::Snapshot() const
    {
        const std::lock_guard lock(_mutex);
        std::vector<std::shared_ptr<Connection>> result;
        result.reserve(_connections.size());
        for (const auto &entry : _connections)
            result.push_back(entry.second);
        return result;
    }

    void DBConnMgr::DeleteUser(const std::string &user, const std::string &session)
    {
        bool complete = true;
        for (const auto &connection : Snapshot())
        {
            // 退出登录时按会话回收，Excel 默认连接保留。
            if (connection->id != DBConnMgr::kExcelConnection && connection->user == user && (session.empty() || connection->session == session))
                complete = Close(connection) && complete;
        }
        if (!complete)
            throw Chat2DataException(ErrorCode::DB_CLEANUP_FAILED);
    }

    bool DBConnMgr::IsSQLiteInUse(const std::string &file) const
    {
        const auto key = Utils::ToAsciiLower(file);
        const std::lock_guard lock(_mutex);
        // 查找是否有连接的 file 字段与指定文件 ID 匹配，覆盖建连、就绪和清理三个阶段
        return !key.empty() && std::any_of(_connections.begin(), _connections.end(),
                                           [&](const auto &entry)
                                           { return entry.second->file == key; });
    }

    void DBConnMgr::Reap(std::chrono::seconds idle)
    {
        for (const auto &connection : Snapshot())
        {
            // 默认连接不会被回收，工作副本由各自的物理连接持有
            if (connection->id == DBConnMgr::kExcelConnection)
                continue;
            {
                // 使用 try_to_lock 避免阻塞其他线程的操作锁，若无法获取则跳过本轮回收
                const std::unique_lock operation(connection->operation, std::try_to_lock);
                if (!operation)
                    continue;
                const std::lock_guard lock(_mutex);
                // 连接空闲超过指定时间则标记为关闭，等待后续回收
                if (connection->state == Connection::State::Ready && Clock::now() - connection->last_used >= idle)
                    connection->state = Connection::State::Closing;
                if (connection->state != Connection::State::Closing)
                    continue;
            }
            if (Close(connection))
                INF("数据库连接已回收，连接 ID {}", connection->id);
        }
    }

    void DBConnMgr::Shutdown()
    {
        for (const auto &connection : Snapshot())
            Close(connection);
    }

    // 在进程启动时清理上次运行遗留的连接专用目录
    void DBConnMgr::RecoverCopies()
    {
        // 进程重启后旧连接全部失效，只回收本服务命名的连接目录。
        for (const auto &entry : std::filesystem::directory_iterator(_copies))
        {
            const auto name = entry.path().filename().string();
            if (name.size() == 37 && name.compare(0, 5, "conn-") == 0 &&
                std::all_of(name.begin() + 5, name.end(), [](char ch)
                            { return Utils::IsAsciiDigit(ch) || (ch >= 'a' && ch <= 'f'); }))
                std::filesystem::remove_all(entry.path());
        }
    }

    namespace
    {
        constexpr auto kBackupError = ErrorCode::DB_BACKUP_FAILED;

        // 预期返回一条结果
        const ResultRow &One(const QueryResult &result)
        {
            DBDeadline::Check(result, kBackupError);
            if (result.rows.size() != 1)
                throw Chat2DataException(kBackupError);
            return result.rows.front();
        }

        // 创建mysql的工作副本
        void MySQLBackup(IDatabase &database, const std::string &table, const std::string &copy, const TableInfo &schema)
        {
            // 1. 检查源表引擎、列特性和外键，确保副本结构及事务行为受支持。
            const auto settings = database.executeQuery(
                "SELECT ENGINE, AUTO_INCREMENT FROM INFORMATION_SCHEMA.TABLES "
                "WHERE TABLE_SCHEMA=DATABASE() AND BINARY TABLE_NAME=BINARY ?",
                {table});
            const auto &options = One(settings);
            if (std::get<std::string>(options[0]) != "InnoDB") // 仅支持 InnoDB 引擎
                throw Chat2DataException(kBackupError);
            const auto unsupported = database.executeQuery(
                "SELECT COUNT(*) FROM INFORMATION_SCHEMA.COLUMNS WHERE TABLE_SCHEMA=DATABASE() "
                "AND BINARY TABLE_NAME=BINARY ? AND (EXTRA LIKE '%VIRTUAL GENERATED%' "
                "OR EXTRA LIKE '%STORED GENERATED%' OR EXTRA LIKE '%INVISIBLE%')",
                {table});
            if (DBQueryUtils::ReadCount(One(unsupported)[0]) != 0)
                throw Chat2DataException(kBackupError, ErrorDetail::Hidden);
            const auto references = database.executeQuery(
                "SELECT COUNT(*) FROM INFORMATION_SCHEMA.TABLE_CONSTRAINTS WHERE TABLE_SCHEMA=DATABASE() "
                "AND BINARY TABLE_NAME=BINARY ? AND CONSTRAINT_TYPE='FOREIGN KEY'",
                {table});
            if (DBQueryUtils::ReadCount(One(references)[0]) != 0)
                throw Chat2DataException(kBackupError, ErrorDetail::MySQLForeign);

            // 2. 用 LIKE 创建连接级临时表，保留列定义、主键和唯一索引。
            const auto source = database.quoteIdentifier(table);
            DBDeadline::Check(database.executeModify("CREATE TEMPORARY TABLE " + copy + " LIKE " + source), kBackupError);

            // 3. 将原表的所有列数据复制到临时表。
            const auto columns = DBQueryUtils::QuoteColumns(database, DBQueryUtils::ColumnNames(schema));
            DBDeadline::Check(database.executeModify("INSERT INTO " + copy + " (" + columns + ") SELECT " + columns + " FROM " + source), kBackupError);

            // 4. 校验自增序列不会因复制而回退，避免后续新增记录复用已分配编号。
            for (const auto &column : schema.columns)
            {
                if (!column.autoIncrement.value_or(false) || std::holds_alternative<std::monostate>(options[1]))
                    continue;
                const auto name = database.quoteIdentifier(column.name);
                const auto max = database.executeQuery("SELECT GREATEST(COALESCE(MAX(" + name + "),0),0) FROM " + copy);
                const auto largest = DBQueryUtils::ReadCount(One(max)[0]);
                // 如果原表下一个编号比副本最大值加 1 大很多，就拒绝创建副本，防止因原表曾删除末尾记录而让编号回退
                const auto next = DBQueryUtils::ReadCount(options[1]);
                if (next > largest && next - largest > 1)
                    throw Chat2DataException(kBackupError, ErrorDetail::Sequence);
            }
        }

        // 将 SQLite 返回的 CREATE DDL 词法化，并确认它是一条可解析的建表或建索引语句。
        std::vector<SQLValidator::Token> SQLiteDefinitionTokens(std::string_view sql)
        {
            std::vector<SQLValidator::Token> tokens;
            if (!SQLValidator::tokenize(sql, false, tokens).empty() || tokens.size() < 4 || !tokens[0].is("create"))
                throw Chat2DataException(kBackupError);
            return tokens;
        }

        // 校验 CREATE DDL 的语句头，并截取列/索引定义部分，供临时副本使用新名称重建。
        std::string SQLiteDefinition(const std::string &sql, const std::vector<SQLValidator::Token> &tokens, bool index)
        {
            const auto paren = std::find_if(tokens.begin(), tokens.end(),
                                            [](const auto &token)
                                            { return token.is("("); });
            if (paren == tokens.end())
                throw Chat2DataException(kBackupError);

            // SQLite 返回规范化的 CREATE 语句；保留括号内定义，目标表/索引名由副本逻辑重新生成。
            const auto prefix = static_cast<std::size_t>(paren - tokens.begin());
            if (index)
            {
                const std::size_t keyword = tokens[1].is("unique") ? 2 : 1;
                if (prefix != keyword + 4 || !tokens[keyword].is("index") || !tokens[keyword + 2].is("on"))
                    throw Chat2DataException(kBackupError);
            }
            else if (!tokens[1].is("table") || !(prefix == 3 || (prefix == 6 && tokens[2].is("if") && tokens[3].is("not") && tokens[4].is("exists"))))
                throw Chat2DataException(kBackupError);
            return sql.substr(paren->offset);
        }

        void SQLiteBackup(IDatabase &database, const std::string &table, const std::string &name, const TableInfo &schema, std::set<std::string> &visiting, std::set<std::string> &ready)
        {
            // TEMP 外键只能引用 TEMP 父表。在副本的独立连接中按依赖顺序复制，保留主键和唯一索引。
            const auto key = Utils::ToAsciiLower(table);
            if (ready.count(key))
                return;
            if (visiting.size() >= 32 || !visiting.insert(key).second)
                throw Chat2DataException(kBackupError, ErrorDetail::Parent);
            const auto definition = database.executeQuery("SELECT sql FROM main.sqlite_schema WHERE type='table' AND name=?", {table});
            const auto &sql = std::get<std::string>(One(definition)[0]);
            const auto table_tokens = SQLiteDefinitionTokens(sql);
            const auto unsupported = database.executeQuery("SELECT COUNT(*) FROM pragma_table_xinfo(?, 'main') WHERE hidden<>0", {table});
            if (DBQueryUtils::ReadCount(One(unsupported)[0]) != 0)
                throw Chat2DataException(kBackupError, ErrorDetail::Hidden);
            const auto parents = database.executeQuery(R"(SELECT DISTINCT "table" FROM pragma_foreign_key_list(?, 'main'))", {table});
            DBDeadline::Check(parents, kBackupError);
            for (const auto &row : parents.rows)
            {
                const auto parent = database.getTableStruct(std::get<std::string>(row[0]));
                if (!parent)
                    throw Chat2DataException(kBackupError, ErrorDetail::Parent);
                SQLiteBackup(database, parent.value.name, parent.value.name, parent.value, visiting, ready);
            }
            visiting.erase(key);
            ready.insert(key);
            const auto source = database.quoteIdentifier(table);
            const auto copy = database.quoteIdentifier(name);

            // 2. 按源表定义在 temp schema 创建临时表。
            const auto table_sql = "CREATE TEMP TABLE " + copy + SQLiteDefinition(sql, table_tokens, false);
            DBDeadline::Check(database.executeModify(table_sql), kBackupError);

            // 3. 将 main 原表的数据复制到 temp 临时表。
            const auto columns = DBQueryUtils::QuoteColumns(database, DBQueryUtils::ColumnNames(schema));
            DBDeadline::Check(database.executeModify("INSERT INTO temp." + copy + " (" + columns + ") SELECT " + columns + " FROM main." + source), kBackupError);

            // 4. 在 temp schema 重建原表的索引，并为副本生成独立索引名。
            const auto indexes = database.executeQuery("SELECT sql FROM main.sqlite_schema WHERE type='index' AND tbl_name=? AND sql IS NOT NULL", {table});
            DBDeadline::Check(indexes, kBackupError);
            unsigned index = 0;
            for (const auto &row : indexes.rows)
            {
                const auto &index_sql = std::get<std::string>(row[0]);
                const auto tokens = SQLiteDefinitionTokens(index_sql);
                const auto unique = tokens[1].is("unique") ? "UNIQUE " : "";
                const auto index_name = database.quoteIdentifier(name + "_" + std::to_string(index++));
                DBDeadline::Check(database.executeModify(std::string("CREATE ") + unique + "INDEX temp." + index_name + " ON " + copy + SQLiteDefinition(index_sql, tokens, true)), kBackupError);
            }

            // 5. 如果原表启用了 AUTOINCREMENT，同步其序列值，避免后续编号回退。
            if (std::any_of(table_tokens.begin(), table_tokens.end(),
                            [](const auto &token)
                            { return token.is("autoincrement"); }))
            {
                const auto sequence = database.executeQuery("SELECT seq FROM main.sqlite_sequence WHERE name=?", {table});
                DBDeadline::Check(sequence, kBackupError);
                // 如果原表有记录，则将序列值写入副本；否则不创建序列，避免后续新增记录复用已分配编号
                if (!sequence.rows.empty())
                {
                    const auto next = std::get<std::int64_t>(sequence.rows.front().front());
                    DBDeadline::Check(database.executeModify("DELETE FROM temp.sqlite_sequence WHERE name=?", {name}), kBackupError);
                    DBDeadline::Check(database.executeModify("INSERT INTO temp.sqlite_sequence(name,seq) VALUES(?,?)", {name, next}), kBackupError);
                }
            }
        }
    }

    DBBackup DBConnMgr::Connection::CreateBackup(const std::string &table, TableInfo schema) const
    {
        DBBackup backup;
        backup.table = std::string(DBConnMgr::kBackupTablePrefix) + Utils::GenerateSecureId();
        backup.schema = std::move(schema);
        backup.database = open_backup();
        // 副本使用专用物理连接，关闭连接即可回收整张临时表。
        if (type == DBType::MYSQL)
            MySQLBackup(*backup.database, table, backup.database->quoteIdentifier(backup.table), backup.schema);
        else
        {
            std::set<std::string> visiting, ready;
            SQLiteBackup(*backup.database, table, backup.table, backup.schema, visiting, ready);
        }
        return backup;
    }
}

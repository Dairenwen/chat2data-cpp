#pragma once

#include "database.hpp"
#include "errorHandler.hpp"

#include <bthread/mutex.h>

#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace chat2data
{
    // 跟踪同步数据库操作的截止时间，SQLite 每隔一定指令数检查是否超时。
    class DBDeadline
    {
    public:
        /**
         * @brief 在当前线程设置执行截止时间，析构时恢复上一级预算。
         */
        explicit DBDeadline(std::chrono::milliseconds timeout);
        ~DBDeadline();
        DBDeadline(const DBDeadline &) = delete;
        DBDeadline &operator=(const DBDeadline &) = delete;

        /**
         * @brief 检查当前执行预算，超时时抛出 DB_TIMEOUT。
         */
        void Check() const;

        // 将驱动错误映射成业务错误，并优先报告已超时的操作。
        static void Check(const DriverStatus &status, ErrorCode code);

    private:
        friend class DBConnMgr;
        static void InstallSQLiteBudget();
        std::chrono::steady_clock::time_point _previous;
    };

    using DBDriverCreator = std::function<std::unique_ptr<IDatabase>(const DBConfig &)>;

    struct DBResourceKey
    {
        std::string user;   // Excel 文件所属用户。
        std::string file;   // Excel 业务文件 ID。
        std::string source; // Excel 原件的 FastDFS 批次 ID。
        std::string chat;   // Excel 工作副本关联的聊天会话。
        std::string table;  // 原表名。普通连接仅使用此字段。

    private:
        auto Fields() const { return std::tie(user, file, source, chat, table); }

    public:
        bool operator<(const DBResourceKey &other) const { return Fields() < other.Fields(); }
        bool operator==(const DBResourceKey &other) const { return Fields() == other.Fields(); }
    };

    // 每个临时副本由创建它的驱动独占。关闭该驱动即可释放临时表及索引。
    struct DBBackup
    {
        std::string table;                   // 工作副本的实际表名
        TableInfo schema;                    // 复制时保留的原表结构
        std::unique_ptr<IDatabase> database; // 持有临时表的专用物理连接
        bool usable = true;                  // 工作副本的事务状态已确认，可继续访问
    };

    // 管理连接归属、本地 SQLite 副本和连接的关闭状态
    class DBConnMgr
    {
    public:
        static constexpr char kExcelConnection[] = "excel_default"; // Excel 默认连接 ID，服务内部使用
        static constexpr char kBackupTablePrefix[] = "c2d_copy_";   // 工作副本的表名前缀，服务内部使用

        struct Connection
        {
            std::string id;                                          // RPC 使用的逻辑连接 ID。
            std::string user;                                        // 持有连接的用户 ID，Excel 默认连接为空。
            std::string session;                                     // 创建连接时的登录会话 ID。
            std::string node;                                        // 创建连接的节点。
            std::string file;                                        // 当前连接占用的 SQLite 业务文件 ID。
            std::string source;                                      // SQLite 原件的 FastDFS ID。
            std::uint64_t created_ms = 0;                            // 创建时间，Unix 毫秒。
            DBType type = DBType::MYSQL;                             // 数据库类型
            bool readonly = false;                                   // SQLite 副本的只读模式。
            std::filesystem::path directory;                         // SQLite 连接专用目录。
            std::unique_ptr<IDatabase> database;                     // 读取原表的驱动。
            std::function<std::unique_ptr<IDatabase>()> open_backup; // 使用同一配置打开独立物理连接。
            std::map<DBResourceKey, DBBackup> backups;               // 按授权范围索引工作副本。

            // 创建一条专用物理连接，复制授权表的数据和支持的约束。
            DBBackup CreateBackup(const std::string &table, TableInfo schema) const;

        private:
            friend class DBConnMgr;
            enum class State
            {
                Connecting,
                Ready,
                Closing
            };
            State state = State::Connecting;                 // 由连接管理器的索引锁保护。
            bthread::Mutex operation;                        // 串行化本连接的驱动操作和资源清理。
            std::chrono::steady_clock::time_point last_used; // 由操作锁保护，用于空闲回收。
        };

        // 持有操作锁直至轮到下一次请求，同时在结束时更新连接活动时间。
        class Lease
        {
        public:
            Lease(Lease &&) noexcept = default;
            ~Lease();
            Connection &operator*() const { return *_connection; }
            Connection *operator->() const { return _connection.get(); }

        private:
            friend class DBConnMgr;
            Lease(const DBConnMgr &manager, std::shared_ptr<Connection> connection);
            std::shared_ptr<Connection> _connection;
            std::unique_lock<bthread::Mutex> _lock;
        };

        /**
         * @brief 保存驱动工厂，初始化连接副本目录和 SQLite 执行预算。
         */
        DBConnMgr(DBDriverCreator creator, std::filesystem::path copies, std::string node);
        ~DBConnMgr();

        /**
         * @brief 登记连接和可能的 SQLite 文件占用，再准备物理连接。
         * @param prepare 在连接操作锁内定位原件和打开驱动。
         * @param internal 为 true 时使用服务持有的 Excel 默认连接 ID。
         */
        std::string Connect(std::string user, std::string session, std::string file, const std::function<void(Connection &)> &prepare, bool internal = false);
        /**
         * @brief 根据配置打开原表驱动，保存创建工作副本所需的连接配置。
         */
        void Open(Connection &connection, std::shared_ptr<const DBConfig> config);
        /**
         * @brief 核对连接归属后获取操作锁，仅返回已就绪的连接。
         */
        Lease Acquire(const std::string &id, const std::string &user, bool internal = false) const;
        /**
         * @brief 关闭指定用户的连接并回收关联资源。
         */
        void Disconnect(const std::string &id, const std::string &user);
        /**
         * @brief 批量关闭指定用户的普通连接。
         * @param session 指定登录会话时，仅关闭该会话建立的连接。
         */
        void DeleteUser(const std::string &user, const std::string &session = {});
        /**
         * @brief 查询文件是否有正在建立、使用或清理的 SQLite 连接。
         */
        bool IsSQLiteInUse(const std::string &file) const;

        /**
         * @brief 回收已空闲的连接，重试上次失败的清理。
         */
        void Reap(std::chrono::seconds idle);
        /**
         * @brief 在 RPC 排空后关闭全部连接，包括 Excel 默认连接。
         */
        void Shutdown();
        /**
         * @brief 启动时清除上次进程留下的连接专用目录。
         */
        void RecoverCopies();

    private:
        std::shared_ptr<Connection> Find(const std::string &id, const std::string &user, bool internal) const;
        bool Close(const std::shared_ptr<Connection> &connection);
        std::vector<std::shared_ptr<Connection>> Snapshot() const;

        DBDriverCreator _create;
        std::filesystem::path _copies;
        std::string _node;
        mutable std::mutex _mutex; // 保护连接索引和连接状态
        std::unordered_map<std::string, std::shared_ptr<Connection>> _connections;
    };
}

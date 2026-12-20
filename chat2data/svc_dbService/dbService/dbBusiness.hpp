#pragma once

#include "dbConnMgr.hpp"
#include "dbService.pb.h"
#include "dbExcel.hpp"
#include "fileInfoEntity.hpp"
#include "excelParseService.pb.h"

#include <chrono>
#include <filesystem>
#include <optional>

namespace chat2data
{
    struct DBFile
    {
        FileInfoEntity info;             // 文件归属、类型、状态及 FastDFS 原件信息
        std::vector<std::string> tables; // 按工作簿顺序保存的实际表名
    };

    struct DBFileDependencies
    {
        // 按业务文件 ID 一致读取元数据和表映射
        std::function<std::optional<DBFile>(const std::string &)> read;
        // 传入请求 ID、登录会话 ID、用户 ID 和文件 ID，返回 SQLite 的 FastDFS ID
        std::function<std::string(const std::string &, const std::string &, const std::string &, const std::string &)> locate_sqlite;
        // 按 FastDFS ID 下载完整原件，成功时填充二进制数据
        std::function<bool(const std::string &, std::string &)> download;
        // 按清单中的物理表名删除 Excel 动态表，可重复调用
        std::function<void(const std::string &)> drop_excel_table;
    };

    struct DBContext
    {
        std::string request;    // RPC 请求 ID
        std::string session;    // 登录会话 ID
        std::string user;       // 调用方鉴权得到的用户 ID
        std::string connection; // 普通连接 ID 或 Excel 默认连接 ID
        std::string file;       // SQLite 连接或 Excel 操作使用的业务文件 ID
        std::string chat;       // Excel 工作副本隔离使用的聊天会话 ID
    };

    struct DBLimits
    {
        std::uint32_t query_rows = 1000;                    // SQL 查询的最大结果行数。
        std::uint32_t sample_rows = 100;                    // 单次采样的最大行数。
        std::uint64_t write_rows = 10000;                   // 单轮写入允许影响的最大行数。
        std::size_t response_bytes = 8 * 1024 * 1024;       // 单次 RPC 响应字节上限。
        std::chrono::milliseconds execution_timeout{15000}; // 查询和 SQL 执行的时间预算。
    };

    struct DBPage
    {
        TableInfo schema;    // 当前目标表的可见列和索引。
        QueryResult result;  // 当前页的行数据。
        std::uint64_t count; // 数据总行数。
        std::uint64_t pages; // 总页数，空表也记为一页。
        std::uint32_t page;  // 从 1 开始的实际页码。
        std::uint32_t size;  // 本次使用的页容量。
    };

    struct DBExecution
    {
        bool is_query;      // 查询结果携带数据行，写入结果携带影响行数。
        QueryResult result; // 驱动执行结果。
    };

    class DBBusiness
    {
    public:
        /**
         * @brief 组装业务依赖，创建持久化清单和 Excel 默认 MySQL 连接。
         * @param state 清单和 SQLite 本地副本使用的服务目录。
         */
        DBBusiness(DBDriverCreator creator, DBFileDependencies files, const std::filesystem::path &state,
                   std::string node, MySQLConfig excel_config, int sqlite_busy_ms, DBLimits limits);
        ~DBBusiness();

        /**
         * @brief 启动时清理遗留 SQLite 副本，并根据文件状态恢复 Excel 批次。
         */
        void Recover();
        /**
         * @brief 按持久化进度重试 Excel 资源清理。
         * @param include_completed 同时核对已完成批次，供启动恢复使用。
         */
        void RetryExcelCleanup(bool include_completed = false);
        // 供 RPC 连接操作和服务器回收任务访问连接管理器。
        DBConnMgr &Connections() { return _connections; }
        // RPC 结果序列化的字节上限。
        std::size_t ResponseLimit() const { return _limits.response_bytes; }

        /**
         * @brief 使用请求中的连接信息和服务的超时及 TLS 策略打开 MySQL。
         * @return 归属当前用户的连接 ID。
         */
        std::string ConnectMySQL(const DBContext &context, MySQLConfig config);
        /**
         * @brief 登记文件占用，下载 SQLite 原件并打开连接专用副本。
         * @param readonly 按只读模式打开副本，拒绝写入类 SQL。
         * @return 归属当前用户的连接 ID。
         */
        std::string ConnectSQLite(const DBContext &context, bool readonly);
        /**
         * @brief 列出当前用户通过普通连接可以访问的原表。
         */
        std::vector<std::string> ListTables(const DBContext &context);
        /**
         * @brief 从同一张原表或工作副本读取列结构、总行数和指定页。
         * @param original 为 true 时读取原表，否则优先读取工作副本。
         * @param page 从 1 开始，0 取默认值 1。
         * @param size 每页行数，0 取默认值 50。
         */
        DBPage GetTableData(const DBContext &context, const std::string &table, bool original,
                            std::uint32_t page, std::uint32_t size);
        /**
         * @brief 查询指定表的可见列、主键和索引。
         */
        TableInfo GetTableStruct(const DBContext &context, const std::string &table, bool original, chat2Data::GetTableStructResult *planning = nullptr);
        /**
         * @brief 按授权范围读取指定表的前若干行。
         * @param limit 采样行数，0 取默认值 5。
         */
        QueryResult GetSampleData(const DBContext &context, const std::string &table, bool original, std::uint32_t limit);
        /**
         * @brief 校验单表 SQL，查询选定表或在隔离副本中执行一轮写入。
         * @param params 按占位符出现顺序排列的参数。
         */
        DBExecution ExecuteSQL(const DBContext &context, std::string_view sql, const PreparedParams &params);
        /**
         * @brief 返回当前连接或 Excel 聊天范围内已有工作副本的原表名。
         */
        std::vector<std::string> GetConnTempTables(const DBContext &context);

        /**
         * @brief 按工作簿顺序导入整批数据并返回表映射。
         * @param source 原件的 FastDFS ID，用于识别上传批次和重试。
         */
        std::vector<ExcelSheetRecord> ImportExcel(const DBContext &context, const std::string &source, const google::protobuf::RepeatedPtrField<chat2Data::WorksheetData> &sheets);
        /**
         * @brief 封存上传批次，按清单释放它的工作副本和动态表。
         */
        void DropExcel(const DBContext &context, const std::string &source);
        /**
         * @brief 释放指定用户在该文件、聊天会话下的全部工作副本，允许重复清理。
         */
        void ReleaseExcelSession(const std::string &user, const std::string &file, const std::string &chat);

    private:
        struct Access;
        struct Target;

        // 同一 Excel 文件的访问、导入和清理共用锁，连接操作锁在其后获取。
        std::shared_ptr<bthread::Mutex> FileLock(const std::string &file);
        std::optional<DBFile> ReadFile(const std::string &file) const;
        DBConnMgr::Lease ExcelConnection();
        std::vector<std::string> ListTables(DBConnMgr::Connection &connection);
        // 校验原表归属，再按请求选择实际查询目标。
        Target ReadTarget(Access &access, const std::string &table, bool original);
        void Cleanup(const ExcelBatch &batch, DBConnMgr::Connection &connection);

        DBFileDependencies _files;                                                  // 文件元数据查询、原件定位和下载、动态表删除的适配函数
        DBLimits _limits;                                                           // 限制信息
        MySQLConfig _mysql_policy;                                                  // 外部 MySQL 连接继承的超时及 TLS 策略。
        int _sqlite_busy_ms;                                                        // SQLite 忙等待毫秒数，使用默认值 1000。
        DBManifest _manifest;                                                       // Excel 批次和动态表的持久化清单
        DBConnMgr _connections;                                                     // 连接管理器，持有 MySQL 和 SQLite 连接，按用户和连接 ID 归属。
        std::mutex _file_mutex;                                                     // 保护文件锁索引，文件业务由各自的锁串行化。
        std::unordered_map<std::string, std::weak_ptr<bthread::Mutex>> _file_locks; // 按业务文件 ID 索引的弱引用锁，避免重复创建和泄漏。
    };
}

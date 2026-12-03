#pragma once

#include "BreezeFDFS.hpp"
#include "dbBusiness.hpp"

#include <condition_variable>
#include <memory>
#include <thread>

namespace brpc
{
    class Server;
}
namespace chat2data
{
    class DBServiceImpl;
}

class SvcProvider;
class SvcWatcher;

namespace chat2data
{
    struct DBServerConfig
    {
        int port;                              // brpc 监听端口。
        std::string service_name;              // 本服务在 etcd 中的注册名称。
        std::string service_address;           // 发布给调用方的 RPC 地址。
        std::string registry_address;          // etcd 地址
        std::string file_service;              // 用于发现 FileService 的服务名。
        Breezefdfs::fdfs_settings fdfs;        // 下载 SQLite 原件使用的 FastDFS 配置。
        MySQLConfig mysql;                     // Excel 默认连接及文件元数据的 MySQL 配置。
        std::filesystem::path state_directory; // 清单和 SQLite 副本目录。
        int sqlite_busy_ms;                    // SQLite 文件锁等待时间，单位毫秒。
        int file_rpc_timeout_ms;               // 文件服务 RPC 超时，单位毫秒。
        int max_concurrency;                   // brpc 最大在途请求数。
        std::chrono::seconds idle_time;        // 普通连接的最大空闲时间。
        std::chrono::seconds reap_interval;    // 资源回收间隔
        DBLimits limits;                       // 查询、写入和响应限制。
    };

    // 析构时撤销服务注册，排空 RPC 和回收任务，再释放连接及下游依赖。
    class DBServer
    {
    public:
        /**
         * @brief 先停止注册与接入，再排空 RPC、停止回收线程并释放依赖。
         */
        ~DBServer();

    private:
        friend class DBServerBuilder;
        explicit DBServer(const Breezefdfs::fdfs_settings &settings);

        std::unique_ptr<DBBusiness> _business;
        std::unique_ptr<DBServiceImpl> _service;
        std::unique_ptr<brpc::Server> _listener;
        std::unique_ptr<SvcWatcher> _watcher;
        std::unique_ptr<SvcProvider> _provider;
        std::mutex _reaper_mutex;
        std::condition_variable _reaper_wakeup;
        bool _stopping = false; // 由回收线程互斥锁保护的退出标志
        std::thread _reaper;    // 资源回收线程，定期清理空闲连接和 SQLite 副本
    };

    class DBServerBuilder
    {
    public:
        /**
         * @brief 保存 gflags 解析得到的服务配置。
         */
        explicit DBServerBuilder(DBServerConfig config);
        /**
         * @brief 校验配置，恢复资源并完成 brpc 监听、服务发现和 etcd 注册。
         */
        std::unique_ptr<DBServer> Build() const;

    private:
        DBServerConfig _config;
    };
}

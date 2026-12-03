#include "dbServer.hpp"

#include "BreezeEtcd.hpp"
#include "BreezeLog.hpp"
#include "BreezeODB.hpp"
#include "BreezeRPC.hpp"
#include "databaseFactory.hpp"
#include "dbServiceImpl.hpp"
#include "utils.hpp"

#include <algorithm>
#include <netdb.h>
#include <utility>

namespace chat2data
{
    namespace
    {
        // 检查服务名是否符合 etcd 约束，不能包含斜杠
        bool IsService(const std::string &name)
        {
            return !name.empty() && name.find('/') == name.npos;
        }

        void Validate(const DBServerConfig &config)
        {
            if (!Utils::IsValidPort(config.port) || !Utils::IsValidHostPort(config.service_address) ||
                config.registry_address.empty() || !IsService(config.service_name) || !IsService(config.file_service) ||
                config.fdfs.trackers.empty() || config.fdfs.connect_timeout <= 0 || config.fdfs.network_timeout <= 0 ||
                !config.mysql.validConfig() || config.state_directory.empty() || config.sqlite_busy_ms < 0 ||
                config.file_rpc_timeout_ms <= 0 || config.max_concurrency <= 0 || config.idle_time.count() <= 0 ||
                config.reap_interval.count() <= 0 || config.limits.query_rows == 0 || config.limits.sample_rows < 5 ||
                config.limits.write_rows == 0 || config.limits.response_bytes < 1024 ||
                config.limits.execution_timeout.count() <= 0)
                throw Chat2DataException(ErrorCode::DB_SERVER_CONFIG_INVALID);
            // 校验trackers是否可解析，避免启动后才发现无法连接
            for (const auto &tracker : config.fdfs.trackers)
            {
                if (!Utils::IsValidHostPort(tracker))
                    throw Chat2DataException(ErrorCode::DB_SERVER_CONFIG_INVALID);
                const auto host = tracker.substr(0, tracker.rfind(':'));
                addrinfo hints{};
                hints.ai_family = AF_INET;
                hints.ai_socktype = SOCK_STREAM;
                addrinfo *resolved = nullptr;
                if (getaddrinfo(host.c_str(), nullptr, &hints, &resolved) != 0)
                    throw Chat2DataException(ErrorCode::DB_SERVER_CONFIG_INVALID);
                freeaddrinfo(resolved);
            }
        }
    }

    DBServer::DBServer(const Breezefdfs::fdfs_settings &settings)
    {
        Breezefdfs::FDFSClient::init(settings);
    }

    DBServer::~DBServer()
    {
        // 停止续租并排空在途 RPC，业务和下游依赖释放在回收线程退出之后
        _provider.reset();
        if (_listener)
        {
            _listener->Stop(0);
            _listener->Join();
            _listener.reset();
        }
        {
            const std::lock_guard lock(_reaper_mutex);
            _stopping = true;
        }
        _reaper_wakeup.notify_all(); // 唤醒回收线程，等待退出
        if (_reaper.joinable())
            _reaper.join();
        _service.reset();
        _business.reset();
        _watcher.reset();
        Breezefdfs::FDFSClient::destroy();
    }

    DBServerBuilder::DBServerBuilder(DBServerConfig config) : _config(std::move(config))
    {
    }

    std::unique_ptr<DBServer> DBServerBuilder::Build() const
    {
        Validate(_config);
        // 探测注册端点后初始化驱动及下游资源。恢复结束后才接入请求。
        etcd::Client registry(_config.registry_address);
        registry.set_grpc_timeout(std::chrono::seconds(2));
        if (!registry.head().get().is_ok())
            throw Chat2DataException(ErrorCode::DB_ETCD_CONNECTION_FAILED);

        auto server = std::unique_ptr<DBServer>(new DBServer(_config.fdfs));
        auto channels = std::make_shared<SvcChannels>();
        channels->setWatch(_config.file_service);
        BreezeODB::mysql_settings metadata{};
        metadata.host = _config.mysql.host;
        metadata.port = _config.mysql.port;
        metadata.db = _config.mysql.database;
        metadata.user = _config.mysql.username;
        metadata.passwd = _config.mysql.password;
        metadata.cset = _config.mysql.charset;
        metadata.connection_pool_size = 2;
        auto files = MakeDBFileDependencies(BreezeODB::DBFactory::mysql(metadata), channels, _config.file_service, _config.file_rpc_timeout_ms);
        auto factory = std::make_shared<DatabaseFactory>();
        // 这里根据配置创建数据库工厂，不同的工厂可以创建不同类型的数据库连接，支持 MySQL、SQLite 等
        server->_business = std::make_unique<DBBusiness>([factory](const DBConfig &config)
                                                         { return factory->createDatabase(config); },
                                                         std::move(files), _config.state_directory,
                                                         _config.service_address, _config.mysql,
                                                         _config.sqlite_busy_ms, _config.limits);
        server->_business->Recover(); // 恢复遗留的 SQLite 副本和清单，保证服务启动后可以继续处理未完成的请求
        server->_service = std::make_unique<DBServiceImpl>(*server->_business);

        // brpc 使用外部持有的 RPC 对象，所有在途请求完成后才释放业务资源。
        server->_listener = std::make_unique<brpc::Server>();
        brpc::ServerOptions options;
        options.has_builtin_services = false;              // 关闭内置的健康检查和状态服务，避免泄露内部信息
        options.max_concurrency = _config.max_concurrency; // 限制在途请求数，避免工作线程阻塞在连接池上
        if (server->_listener->AddService(server->_service.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0 || server->_listener->Start(_config.port, &options) != 0)
            throw Chat2DataException(ErrorCode::DB_SERVER_START_FAILED);

        // 监听就绪后订阅文件服务节点，再把本节点加入注册中心。
        const auto watched = _config.file_service;
        server->_watcher = std::make_unique<SvcWatcher>(
            _config.registry_address,
            [channels, watched](const std::string &name, const std::string &address)
            {
                if (name == watched && !address.empty())
                {
                    channels->addNode(name, address);
                    INF("服务上线 {} {}", name, address);
                }
            },
            [channels, watched](const std::string &name, const std::string &address)
            {
                if (name == watched && !address.empty())
                {
                    channels->delNode(name, address);
                    INF("服务下线 {} {}", name, address);
                }
            });
        // 开启服务发现并注册当前节点，注册失败会导致调用方无法访问 RPC
        if (!server->_watcher->watch())
            throw Chat2DataException(ErrorCode::DB_SERVICE_DISCOVERY_FAILED);
        server->_provider = std::make_unique<SvcProvider>(_config.registry_address, _config.service_name, _config.service_address);
        if (!server->_provider->registry())
            throw Chat2DataException(ErrorCode::DB_SERVICE_REGISTRATION_FAILED);
        INF("RPC 服务已注册，服务名 {}，节点地址 {}", _config.service_name, _config.service_address);

        // 创建资源回收线程，定期清理空闲连接和 SQLite 副本
        server->_reaper = std::thread([instance = server.get(), interval = _config.reap_interval, idle = _config.idle_time]
                                      {
                                            std::unique_lock lock(instance->_reaper_mutex);
                                            // stopping为true结束，为false释放锁等待，最多等待interval时间，
                                            // 唤醒或超时后stopping为true结束，为false只有超时才执行清理，未超时被唤醒会自动继续等待
                                            while (!instance->_reaper_wakeup.wait_for(lock, interval, [&] { return instance->_stopping; }))
                                            {
                                                lock.unlock();// 下面的耗时操作不在锁内执行，避免阻塞其他线程
                                                try
                                                {
                                                    instance->_business->Connections().Reap(idle);
                                                    instance->_business->RetryExcelCleanup();
                                                }
                                                catch (const std::exception &)
                                                {
                                                    WRN("数据库资源回收待重试");
                                                }
                                                lock.lock();
                                            } });
        return server;
    }
}

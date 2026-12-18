#pragma once

#include "BreezeODB.hpp"
#include "BreezeRedis.hpp"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>

namespace brpc
{
    class Server;
}
class SvcChannels;
class SvcProvider;
class SvcWatcher;

namespace chat2data
{
    class AIBusiness;
    class AIServiceImpl;

    // 主程序读取启动参数，构建器按这份配置初始化服务。
    struct AIServerConfig
    {
        int port;                               // brpc 监听端口。
        std::string service_name;               // AI 在 etcd 中的注册名称。
        std::string service_address;            // 网关和文件服务访问 AI 的地址。
        std::string registry_address;           // 注册中心地址。
        std::string file_service;               // 查询工作表映射和预览的文件服务。
        std::string db_service;                 // 执行 SQL 和释放副本的数据库服务。
        std::string db_address;                 // 指定数据库节点，留空时从 etcd 发现。
        std::string user_service;               // 查询注册邮箱的用户服务。
        std::string notify_service;             // 发送分析邮件的通知服务。
        std::string model_config;               // 服务端模型配置文件路径。
        std::filesystem::path state_directory;  // ModelBridge 会话和消息的保存目录。
        std::chrono::milliseconds reply_timeout; // 单轮回复时限。
        BreezeODB::mysql_settings mysql;        // 业务会话库配置。
        Breezeredis::redis_settings redis;      // 单条会话和模型列表的缓存配置。
    };

    class AIServer
    {
    public:
        /**
         * @brief 先停止注册和监听，再等待在途回复及流关闭回调结束。
         */
        ~AIServer();

    private:
        friend class AIServerBuilder;
        std::unique_ptr<SvcChannels> _channels;   // 在途请求和服务发现共用的下游信道。
        std::unique_ptr<SvcWatcher> _watcher;     // 跟踪下游服务的上线和下线。
        std::unique_ptr<AIBusiness> _business;    // 持有模型、会话及数据访问对象。
        std::unique_ptr<AIServiceImpl> _service;  // 处理普通 RPC 和消息流。
        std::unique_ptr<brpc::Server> _listener;  // 接收网关和文件服务的请求。
        std::unique_ptr<SvcProvider> _provider;   // 维护 AI 节点租约。
    };

    class AIServerBuilder
    {
    public:
        /**
         * @brief 保存从启动参数读取的服务配置。
         */
        explicit AIServerBuilder(AIServerConfig config);

        /**
         * @brief 初始化下游依赖，恢复会话后启动监听并注册 AI 节点。
         */
        std::unique_ptr<AIServer> Build() const;

    private:
        AIServerConfig _config;
    };
}

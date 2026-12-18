#include "aiServer.hpp"

#include "BreezeLog.hpp"
#include "Util.hpp"
#include "errorHandler.hpp"

#include <csignal>
#include <gflags/gflags.h>
#include <thread>
#include <utility>

DEFINE_int32(ai_port, 9006, "AI RPC 监听端口");
DEFINE_string(registry_address, "http://dev-etcd:2379", "etcd 地址");
DEFINE_string(ai_service, "aiService", "AI 服务注册名称");
DEFINE_string(ai_address, "", "AI 注册地址，默认使用 dev-env-service 和监听端口");
DEFINE_string(ai_db_address, "", "指定单个数据库节点，留空时通过 etcd 发现");
DEFINE_string(db_service, "dbService", "数据库服务名称");
DEFINE_string(file_service, "fileService", "文件服务名称");
DEFINE_string(user_service, "userService", "用户服务名称");
DEFINE_string(notify_service, "notifyService", "通知服务名称");
DEFINE_string(ai_state_directory, "ai-service-state", "ModelBridge 持久化目录");
DEFINE_string(ai_model_config, "ai-models.json", "服务端模型配置 JSON 路径，默认读取启动目录");
DEFINE_uint32(ai_reply_timeout_ms, 120000, "整轮回复时限，单位毫秒");
DEFINE_string(log_level, "info", "BreezeLog 日志级别");
DEFINE_string(mysql_host, "dev-mysql", "MySQL 服务地址");
DEFINE_uint32(mysql_port, 3306, "MySQL 端口");
DEFINE_string(mysql_database, "chat2data", "业务数据库");
DEFINE_string(mysql_user, "root", "MySQL 用户名");
DEFINE_string(mysql_password, "123456", "MySQL 密码");
DEFINE_string(redis_host, "dev-redis", "Redis 服务地址");
DEFINE_int32(redis_port, 6379, "Redis 端口");
DEFINE_int32(redis_db, 0, "Redis 数据库编号");
DEFINE_string(redis_user, "default", "Redis 用户名");
DEFINE_string(redis_password, "123456", "Redis 密码");

namespace
{
    volatile std::sig_atomic_t exit_requested = 0;

    // 信号处理设置退出标记，监听和存储资源由主线程顺序回收。
    void HandleSignal(int)
    {
        exit_requested = 1;
    }
}

int main(int argc, char **argv)
{
    using chat2data::Chat2DataException;
    using chat2data::ErrorCode;

    // 让 ODB 事务和 ModelBridge 流式请求始终在同一系统线程内完成，避免跨线程的数据库连接和模型状态访问
    gflags::SetCommandLineOption("usercode_in_pthread", "true");
    gflags::ParseCommandLineFlags(&argc, &argv, true);
    auto startup_error = ErrorCode::AI_PERSISTENCE_FAILED;
    try
    {
        const auto level = spdlog::level::from_str(FLAGS_log_level);
        if (level == spdlog::level::off && FLAGS_log_level != "off")
            throw Chat2DataException(ErrorCode::AI_INVALID_INPUT);
        BreezeLog::Logger::setLevel(level);
        modelBridge::Logger::setLevel(level);

        // 将命令行参数交给构建器，模型文件和持久化目录沿用启动目录。
        chat2data::AIServerConfig config{};
        config.port = FLAGS_ai_port;
        config.service_name = FLAGS_ai_service;
        config.service_address = FLAGS_ai_address.empty() ? "dev-env-service:" + std::to_string(config.port) : FLAGS_ai_address;
        config.registry_address = FLAGS_registry_address;
        config.file_service = FLAGS_file_service;
        config.db_service = FLAGS_db_service;
        config.db_address = FLAGS_ai_db_address;
        config.user_service = FLAGS_user_service;
        config.notify_service = FLAGS_notify_service;
        config.state_directory = FLAGS_ai_state_directory;
        config.model_config = FLAGS_ai_model_config;
        config.reply_timeout = std::chrono::milliseconds(FLAGS_ai_reply_timeout_ms);

        config.mysql.host = FLAGS_mysql_host;
        config.mysql.port = FLAGS_mysql_port;
        config.mysql.db = FLAGS_mysql_database;
        config.mysql.user = FLAGS_mysql_user;
        config.mysql.passwd = FLAGS_mysql_password;
        config.mysql.cset = "utf8mb4";
        config.mysql.connection_pool_size = 3;
        config.redis.host = FLAGS_redis_host;
        config.redis.port = FLAGS_redis_port;
        config.redis.db = FLAGS_redis_db;
        config.redis.user = FLAGS_redis_user;
        config.redis.passwd = FLAGS_redis_password;
        config.redis.connection_pool_size = 3;

        std::signal(SIGINT, HandleSignal);
        std::signal(SIGTERM, HandleSignal);
        auto server = chat2data::AIServerBuilder(std::move(config)).Build();
        INF("AI RPC 服务已启动，服务名 {}，监听端口 {}", FLAGS_ai_service, FLAGS_ai_port);
        while (!exit_requested)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        INF("收到退出信号，正在停止 RPC 服务 {}", FLAGS_ai_service);
        return 0;
    }
    catch (const Chat2DataException &error)
    {
        startup_error = error.Code();
    }
    catch (const std::exception &)
    {
    }
    ERR("AI 服务错误码 {}，{}", static_cast<int>(startup_error), chat2data::error2String(startup_error));
    return 1;
}

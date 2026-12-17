#include <brpc/channel.h>
#include <brpc/server.h>

#include "aiServiceImpl.hpp"

#include "BreezeLog.hpp"
#include "BreezeODB.hpp"
#include "BreezeRedis.hpp"
#include "DataManager.hpp"
#include "Util.hpp"
#include "errorHandler.hpp"
#include "utils.hpp"

#include <csignal>
#include <filesystem>
#include <gflags/gflags.h>
#include <thread>

DEFINE_int32(ai_port, 9006, "AI RPC 监听端口");
DEFINE_string(ai_db_address, "127.0.0.1:9005", "数据库 RPC 节点");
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

    gflags::ParseCommandLineFlags(&argc, &argv, true);
    auto startup_error = ErrorCode::AI_PERSISTENCE_FAILED;
    try
    {
        const auto level = spdlog::level::from_str(FLAGS_log_level);
        if ((level == spdlog::level::off && FLAGS_log_level != "off") ||
            !chat2data::Utils::IsValidPort(FLAGS_ai_port) || FLAGS_ai_reply_timeout_ms == 0)
            throw Chat2DataException(ErrorCode::AI_INVALID_INPUT);
        BreezeLog::Logger::setLevel(level);
        modelBridge::Logger::setLevel(level);

        // 模型配置可用后再打开持久化目录，会话重启后使用同一份 SQLite 文件。
        auto models = chat2data::LoadAIModels(FLAGS_ai_model_config);
        INF("AI 模型配置已加载，模型数量 {}", models.size());
        std::filesystem::create_directories(FLAGS_ai_state_directory);
        const auto path = std::filesystem::path(FLAGS_ai_state_directory) / "modelbridge.db";
        auto storage = std::make_shared<modelBridge::DataManager>(path.string());

        // MySQL 保存业务会话的归属和状态，Redis 缓存会话元数据和模型目录。
        BreezeODB::mysql_settings mysql;
        mysql.host = FLAGS_mysql_host;
        mysql.port = FLAGS_mysql_port;
        mysql.db = FLAGS_mysql_database;
        mysql.user = FLAGS_mysql_user;
        mysql.passwd = FLAGS_mysql_password;
        mysql.cset = "utf8mb4";
        mysql.connection_pool_size = 3;
        Breezeredis::redis_settings redis;
        redis.host = FLAGS_redis_host;
        redis.port = FLAGS_redis_port;
        redis.db = FLAGS_redis_db;
        redis.user = FLAGS_redis_user;
        redis.passwd = FLAGS_redis_password;
        redis.connection_pool_size = 3;

        chat2data::AIData data(BreezeODB::DBFactory::mysql(mysql), Breezeredis::RedisFactory::create(redis), FLAGS_mysql_database);
        // 启动恢复也会释放上次遗留的副本，先准备单节点信道。重试由删除流程决定。
        brpc::Channel database;
        brpc::ChannelOptions options;
        options.max_retry = 0;
        options.timeout_ms = 5000;
        if (database.Init(FLAGS_ai_db_address.c_str(), &options) != 0)
            throw Chat2DataException(ErrorCode::AI_DEPENDENCY_FAILED);
        chat2data::AIDependencies dependencies;
        dependencies.release_excel = [&database](const chat2Data::ReleaseExcelSessionRequest &request)
        {
            brpc::Controller controller;
            chat2Data::ReleaseExcelSessionResponse response;
            chat2Data::DatabaseService_Stub stub(&database);
            stub.ReleaseExcelSession(&controller, &request, &response, nullptr);
            if (controller.Failed())
            {
                WRN("调用 ReleaseExcelSession 失败，请求 ID {}，会话 ID {}，RPC 错误码 {}", request.request_id(), request.chat_session_id(), controller.ErrorCode());
                throw Chat2DataException(ErrorCode::AI_DEPENDENCY_FAILED);
            }
            return response;
        };
        chat2data::AIBusiness business(std::move(data), std::move(storage), std::move(models), std::move(dependencies));
        // 先补完上次中断的创建或删除，再开始监听。
        business.Recover();

        std::signal(SIGINT, HandleSignal);
        std::signal(SIGTERM, HandleSignal);
        chat2data::AIServiceImpl service(business, std::chrono::milliseconds(FLAGS_ai_reply_timeout_ms));
        // 服务对象由主函数持有，brpc 使用它处理请求和流回调。
        brpc::Server server;
        const auto address = "127.0.0.1:" + std::to_string(FLAGS_ai_port);
        // 独立阶段仅监听本机，由本地 RPC 客户端验证业务。
        if (server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0 || server.Start(address.c_str(), nullptr) != 0)
            throw Chat2DataException(ErrorCode::AI_DEPENDENCY_FAILED);
        INF("AI RPC 服务已启动，服务名 {}，监听地址 {}", "aiService", address);
        while (!exit_requested)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        // 先停止接收请求，再等已有回复和流关闭回调收尾。
        INF("收到退出信号，正在停止 RPC 服务 {}", "aiService");
        server.Stop(0);
        service.Drain();
        server.Join();
        return 0;
    }
    catch (const Chat2DataException &error)
    {
        startup_error = error.Code();
    }
    catch (const std::exception &)
    {
        // 驱动和本地存储的异常统一沿用持久化错误码，日志输出项目定义的错误描述。
    }
    ERR("AI 服务错误码 {}，{}", static_cast<int>(startup_error), chat2data::error2String(startup_error));
    return 1;
}

#include "dbServer.hpp"

#include "BreezeLog.hpp"
#include "BreezeUtil.hpp"
#include "databaseFlags.hpp"
#include "errorHandler.hpp"

#include <csignal>
#include <gflags/gflags.h>
#include <utility>

DEFINE_string(log_level, "info", "BreezeLog 日志级别");
DEFINE_int32(db_port, 9005, "数据库 RPC 监听端口");
DEFINE_string(db_service, "dbService", "数据库服务注册名称");
DEFINE_string(db_address, "", "RPC 注册地址，默认为 dev-env-service 和监听端口");
DEFINE_string(registry_address, "http://dev-etcd:2379", "etcd 注册端点");
DEFINE_string(file_service, "fileService", "文件服务发现名称");
DEFINE_string(fdfs_trackers, "dev-tracker:22122", "FastDFS Tracker 地址列表，使用逗号分隔");
DEFINE_int32(fdfs_connect_timeout, 30, "FastDFS 连接超时秒数");
DEFINE_int32(fdfs_network_timeout, 30, "FastDFS 网络超时秒数");
DEFINE_string(db_state_directory, "db-service-state", "Excel 导入清单和 SQLite 连接副本目录");
DEFINE_int32(db_file_rpc_timeout_ms, 5000, "定位 SQLite 原件的 RPC 超时毫秒数");
DEFINE_int32(db_max_concurrency, 32, "数据库服务最大在途 RPC 数");
DEFINE_uint32(db_idle_seconds, 3600, "普通连接的最大空闲秒数");
DEFINE_uint32(db_reap_seconds, 300, "连接回收检查间隔秒数");
DEFINE_uint32(db_query_rows, 1000, "模型 SQL 查询最大结果行数");
DEFINE_uint32(db_sample_rows, 100, "最大样本行数");
DEFINE_uint64(db_write_rows, 10000, "单条模型写入最大影响行数");
DEFINE_uint32(db_response_bytes, 8 * 1024 * 1024, "单条 RPC 最大响应字节数");
DEFINE_uint32(db_execution_timeout_ms, 15000, "数据库查询及模型 SQL 的执行预算毫秒数");

namespace
{
    volatile std::sig_atomic_t exit_requested = 0;

    void HandleSignal(int)
    {
        exit_requested = 1;
    }
}

int main(int argc, char **argv)
{
    using chat2data::Chat2DataException;
    using chat2data::ErrorCode;

    // 先读命令行配置并初始化日志，再组装数据库服务。
    gflags::ParseCommandLineFlags(&argc, &argv, true);
    auto startup_error = ErrorCode::DB_SERVER_START_FAILED;
    try
    {
        const auto level = spdlog::level::from_str(FLAGS_log_level);
        if (level == spdlog::level::off && FLAGS_log_level != "off")
            throw Chat2DataException(ErrorCode::DB_SERVER_CONFIG_INVALID);
        BreezeLog::Logger::setLevel(level);

        chat2data::DBServerConfig config{};
        config.port = FLAGS_db_port;
        config.service_name = FLAGS_db_service;
        config.service_address = FLAGS_db_address.empty() ? "dev-env-service:" + std::to_string(config.port) : FLAGS_db_address;
        config.registry_address = FLAGS_registry_address;
        config.file_service = FLAGS_file_service;
        BreezeUtil::STR::split(FLAGS_fdfs_trackers, ",", config.fdfs.trackers);
        config.fdfs.connect_timeout = FLAGS_fdfs_connect_timeout;
        config.fdfs.network_timeout = FLAGS_fdfs_network_timeout;
        config.mysql = chat2data::MySQLConfigFromFlags();
        config.state_directory = FLAGS_db_state_directory;
        config.sqlite_busy_ms = chat2data::SQLiteConfigFromFlags().busyTimeoutMs;
        config.file_rpc_timeout_ms = FLAGS_db_file_rpc_timeout_ms;
        config.max_concurrency = FLAGS_db_max_concurrency;
        config.idle_time = std::chrono::seconds(FLAGS_db_idle_seconds);
        config.reap_interval = std::chrono::seconds(FLAGS_db_reap_seconds);
        config.limits = {FLAGS_db_query_rows, FLAGS_db_sample_rows, FLAGS_db_write_rows, FLAGS_db_response_bytes, std::chrono::milliseconds(FLAGS_db_execution_timeout_ms)};

        // 信号只通知主线程，监听与资源清理由服务对象析构处理。
        std::signal(SIGINT, HandleSignal);
        std::signal(SIGTERM, HandleSignal);
        auto server = chat2data::DBServerBuilder(std::move(config)).Build();
        INF("数据库 RPC 服务已启动，服务名 {}，监听端口 {}", FLAGS_db_service, FLAGS_db_port);
        while (!exit_requested)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        INF("收到退出信号，正在停止 RPC 服务 {}", FLAGS_db_service);
        return 0;
    }
    catch (const Chat2DataException &error)
    {
        startup_error = error.Code();
    }
    catch (const std::exception &)
    {
        // 启动日志统一输出项目错误码，凭据和驱动诊断留在依赖层。
    }
    ERR("数据库服务错误码 {}，{}", static_cast<int>(startup_error), chat2data::error2String(startup_error));
    return 1;
}

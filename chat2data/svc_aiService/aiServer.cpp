// brpc 的 Redis 枚举需要先于 hiredis 的同名宏声明。
#include <brpc/server.h>

#include "aiServer.hpp"

#include "BreezeEtcd.hpp"
#include "BreezeLog.hpp"
#include "BreezeRPC.hpp"
#include "DataManager.hpp"
#include "aiServiceImpl.hpp"
#include "errorHandler.hpp"
#include "utils.hpp"

#include <set>
#include <utility>

namespace chat2data
{
    namespace
    {
        // 每次业务调用从服务发现列表取节点。写入、删除和邮件的重试交给业务流程决定。
        template <typename Stub, typename Request, typename Response>
        auto Remote(SvcChannels &channels, std::string name, void (Stub::*method)(google::protobuf::RpcController *, const Request *, Response *, google::protobuf::Closure *))
        {
            return [&channels, name, method](const Request &request)
            {
                auto channel = channels.getNode(name);
                if (!channel)
                {
                    WRN("服务节点不可用，服务名 {}，请求类型 {}，请求 ID {}", name, request.GetDescriptor()->name(), request.request_id());
                    throw Chat2DataException(ErrorCode::AI_DEPENDENCY_FAILED);
                }

                Stub stub(channel.get());
                brpc::Controller controller;
                controller.set_max_retry(0); // 不进行重试
                Response response;
                (stub.*method)(&controller, &request, &response, nullptr); // 调用 RPC 方法
                // 空回执让写入和邮件按结果未知处理，避免用户误以为可以直接重发。
                if (controller.Failed())
                {
                    WRN("调用 {} RPC 失败，请求类型 {}，请求 ID {}，RPC 错误码 {}",
                        name, request.GetDescriptor()->name(), request.request_id(), controller.ErrorCode());
                    return Response{};
                }
                return response;
            };
        }

        AIDependencies Dependencies(SvcChannels &channels, const AIServerConfig &config)
        {
            using namespace chat2Data;
            AIDependencies deps;
            deps.worksheets = Remote(channels, config.file_service, &FileService_Stub::GetWorksheetDBTables);
            deps.preview = Remote(channels, config.file_service, &FileService_Stub::PreviewExcel);
            deps.tables = Remote(channels, config.db_service, &DatabaseService_Stub::ListTables);
            deps.schema = Remote(channels, config.db_service, &DatabaseService_Stub::GetTableStruct);
            deps.sample = Remote(channels, config.db_service, &DatabaseService_Stub::GetSampleData);
            deps.execute = Remote(channels, config.db_service, &DatabaseService_Stub::ExecuteSQL);
            deps.release_excel = Remote(channels, config.db_service, &DatabaseService_Stub::ReleaseExcelSession);
            deps.user = Remote(channels, config.user_service, &UserService_Stub::GetUserInfo);
            deps.mail = Remote(channels, config.notify_service, &NotifyService_Stub::SendEmail);
            return deps;
        }
    }

    AIServer::~AIServer()
    {
        // 流式 RPC 在握手返回后仍可能执行，释放业务对象前等本轮工作结束
        _provider.reset();
        if (_listener)
        {
            _listener->Stop(0);
            _service->Drain();
            _listener->Join();
        }
    }

    AIServerBuilder::AIServerBuilder(AIServerConfig config)
        : _config(std::move(config))
    {
    }

    std::unique_ptr<AIServer> AIServerBuilder::Build() const
    {
        if (!Utils::IsValidPort(_config.port) || _config.reply_timeout.count() <= 0)
            throw Chat2DataException(ErrorCode::AI_INVALID_INPUT);

        // 模型和消息保存在服务端，业务会话的归属和状态由 MySQL 管理。
        auto models = LoadAIModels(_config.model_config);
        INF("AI 模型配置已加载，模型数量 {}", models.size());
        std::filesystem::create_directories(_config.state_directory);
        const auto path = _config.state_directory / "modelbridge.db"; // 创建 ModelBridge 数据库文件，若已存在则打开
        auto storage = std::make_shared<modelBridge::DataManager>(path.string());
        // 通过脚手架中封装好的 BreezeODB 和 Breezeredis 访问 MySQL 和 Redis，业务层只关心数据
        AIData data(BreezeODB::DBFactory::mysql(_config.mysql), Breezeredis::RedisFactory::create(_config.redis), _config.mysql.db);

        // 先取得下游节点，启动恢复时可能需要释放上次未清理的 Excel 副本。
        auto server = std::make_unique<AIServer>();
        server->_channels = std::make_unique<SvcChannels>();
        auto &channels = *server->_channels;
        std::set<std::string> watched{_config.file_service, _config.user_service, _config.notify_service};
        if (_config.db_address.empty())
            watched.insert(_config.db_service);
        else
            channels.addNode(_config.db_service, _config.db_address);
        server->_watcher = std::make_unique<SvcWatcher>(
            _config.registry_address,
            [&channels, watched](const std::string &name, const std::string &address)
            {
                if (watched.count(name))
                {
                    channels.addNode(name, address);
                    INF("服务上线 {} {}", name, address);
                }
            },
            [&channels, watched](const std::string &name, const std::string &address)
            {
                if (watched.count(name))
                {
                    channels.delNode(name, address);
                    INF("服务下线 {} {}", name, address);
                }
            });
        if (!server->_watcher->watch())
            throw Chat2DataException(ErrorCode::AI_DEPENDENCY_FAILED);

        server->_business = std::make_unique<AIBusiness>(std::move(data), std::move(storage), std::move(models), Dependencies(channels, _config));
        server->_business->Recover();

        // 监听成功后发布节点，此时网关才可以把请求转发给 AI。
        server->_service = std::make_unique<AIServiceImpl>(*server->_business, _config.reply_timeout);
        server->_listener = std::make_unique<brpc::Server>();
        brpc::ServerOptions options;
        options.has_builtin_services = false; // 不启用内置的健康检查和状态页
        if (server->_listener->AddService(server->_service.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
            server->_listener->Start(_config.port, &options) != 0)
            throw Chat2DataException(ErrorCode::AI_DEPENDENCY_FAILED);

        server->_provider = std::make_unique<SvcProvider>(_config.registry_address, _config.service_name, _config.service_address);
        if (!server->_provider->registry())
            throw Chat2DataException(ErrorCode::AI_DEPENDENCY_FAILED);
        INF("RPC 服务已注册，服务名 {}，节点地址 {}", _config.service_name, _config.service_address);
        return server;
    }
}

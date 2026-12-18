#include "aiBusiness.hpp"

#include "aiPlan.hpp"
#include "errorHandler.hpp"
#include "utils.hpp"
#include "BreezeLog.hpp"

#include "DataManager.hpp"
#include "LLMProvider.hpp"
#include "SessionManager.hpp"
#include "Util.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <utility>

namespace chat2data
{
    namespace
    {
        using namespace chat2Data;

        std::string Scene(AIChatSessionType type)
        {
            switch (type)
            {
            case AI_CHAT_SESSION_TYPE_EXCEL:
                return "excel";
            case AI_CHAT_SESSION_TYPE_DB:
                return "db";
            case AI_CHAT_SESSION_TYPE_PLAIN:
                return "plain";
            default:
                throw Chat2DataException(ErrorCode::AI_INVALID_INPUT);
            }
        }

        AIChatSessionType Scene(const std::string &name)
        {
            if (name == "excel")
                return AI_CHAT_SESSION_TYPE_EXCEL;
            if (name == "db")
                return AI_CHAT_SESSION_TYPE_DB;
            return AI_CHAT_SESSION_TYPE_PLAIN;
        }

        bool IsVisible(modelBridge::MessageRole role)
        {
            return role == modelBridge::MessageRole::User || role == modelBridge::MessageRole::Assistant;
        }

        modelBridge::Message ToolMessage(const AIToolActivity &activity)
        {
            // 使用 ModelBridge 的工具角色和标识保存可见结果，普通文本历史仍沿用原格式。
            modelBridge::Message message;
            message.role = modelBridge::MessageRole::Tool;
            message.toolCallId = activity.id();
            message.toolName = activity.tool_name();
            Json::Value data(Json::objectValue);
            data["description"] = activity.description();
            data["status"] = activity.status();
            data["result"] = activity.result();
            data["durationMs"] = activity.duration_ms();
            message.content = modelBridge::compactJson(data);
            return message;
        }

        std::string ModelName(const modelBridge::ModelConfig &model)
        {
            return model.model.displayName.empty() ? model.model.modelName : model.model.displayName;
        }

        std::unique_ptr<modelBridge::LLMProvider> Provider(modelBridge::ApiProtocol protocol)
        {
            using namespace modelBridge;
            switch (protocol)
            {
            case ApiProtocol::OpenAICompatible:
                return std::make_unique<OpenAICompatibleProvider>();
            case ApiProtocol::Gemini:
                return std::make_unique<GeminiProvider>();
            case ApiProtocol::Ollama:
                return std::make_unique<OllamaProvider>();
            }
            throw Chat2DataException(ErrorCode::AI_MODEL_UNAVAILABLE);
        }

        std::string RunModel(const modelBridge::ModelConfig &config, const std::string &system, const std::string &input, const std::vector<modelBridge::Tool> &tools, const AITextSink &output)
        {
            try
            {
                // 每次调用使用独立的 Provider，本次指令和工具的有效期随调用结束。
                auto provider = Provider(config.model.protocol);
                if (!provider->initialize(config))
                    throw Chat2DataException(ErrorCode::AI_MODEL_UNAVAILABLE);
                provider->setSystemPrompt(system);
                provider->setTools(tools);
                // 正文可以逐段返回，读写计划等结构化结果在模型返回完整内容后解析。
                if (output)
                    return provider->sendMessageStream(input, [&](const std::string &delta, bool)
                                                       { if (!delta.empty()) output(delta); })
                        .content;
                return provider->sendMessage(input).content;
            }
            catch (const Chat2DataException &)
            {
                throw;
            }
            catch (const std::exception &)
            {
                throw Chat2DataException(ErrorCode::AI_MODEL_FAILED);
            }
        }

        void CheckId(const std::string &value, std::size_t length)
        {
            if (value.empty() || value.find('\0') != std::string::npos || !Utils::IsValidUtf8Length(value, length))
                throw Chat2DataException(ErrorCode::AI_INVALID_INPUT);
        }
    }

    std::vector<modelBridge::ModelConfig> LoadAIModels(const std::string &path)
    {
        using namespace modelBridge;
        std::ifstream file(path);
        const std::string contents((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        const auto root = Utils::ParseJsonObject(contents);
        const auto &list = root["models"];
        if (!list.isArray() || list.empty())
            throw Chat2DataException(ErrorCode::AI_MODEL_UNAVAILABLE);

        std::vector<ModelConfig> models;
        std::unordered_set<std::string> ids;
        for (const auto &entry : list)
        {
            if (!entry.isObject() || !entry["model"].isObject() || !entry["timeoutSeconds"].isInt())
                throw Chat2DataException(ErrorCode::AI_MODEL_UNAVAILABLE);
            ModelConfig model;
            const auto &info = entry["model"];
            const auto protocol = Utils::ReadJsonString(info, "protocol");
            // 协议只支持openai、gemini和ollama，大小写不敏感
            if (protocol == "openai" || protocol == "OpenAICompatible")
                model.model.protocol = ApiProtocol::OpenAICompatible;
            else if (protocol == "gemini" || protocol == "Gemini")
                model.model.protocol = ApiProtocol::Gemini;
            else if (protocol == "ollama" || protocol == "Ollama")
                model.model.protocol = ApiProtocol::Ollama;
            else
                throw Chat2DataException(ErrorCode::AI_MODEL_UNAVAILABLE);
            model.configId = Utils::ReadJsonString(entry, "configId");
            model.baseUrl = Utils::ReadJsonString(entry, "baseUrl");
            // 直接把配置中的密钥交给 Provider，公开模型目录只包含展示字段。
            model.apiKey = Utils::ReadJsonString(entry, "apiKey");
            model.timeoutSeconds = entry["timeoutSeconds"].asInt();
            model.model.modelName = Utils::ReadJsonString(info, "modelName");
            model.model.displayName = Utils::ReadJsonString(info, "displayName");
            model.model.description = Utils::ReadJsonString(info, "description");
            // 已保存会话通过 configId 找回模型，启动时统一核对 ID 和 Provider 配置。
            if (model.configId.empty() || !ids.insert(model.configId).second || !Utils::IsValidUtf8Length(ModelName(model), 255) || !Provider(model.model.protocol)->initialize(model))
                throw Chat2DataException(ErrorCode::AI_MODEL_UNAVAILABLE);
            models.push_back(std::move(model));
        }
        return models;
    }

    AIBusiness::AIBusiness(AIData data, std::shared_ptr<modelBridge::DataManager> storage, std::vector<modelBridge::ModelConfig> models, AIDependencies dependencies, AIModelRunner runner)
        : _data(std::move(data)), _storage(std::move(storage)),
          _sessions(std::make_unique<modelBridge::SessionManager>(_storage)),
          _models(std::move(models)), _catalog(Json::objectValue), _dependencies(std::move(dependencies)),
          _run_model(runner ? std::move(runner) : AIModelRunner(RunModel))
    {
        // 公开模型目录只包含前端选择模型时需要的字段
        _catalog["models"] = Json::Value(Json::arrayValue);
        for (const auto &model : _models)
        {
            Json::Value entry(Json::objectValue);
            entry["configId"] = model.configId;
            entry["name"] = ModelName(model);
            entry["description"] = model.model.description;
            _catalog["models"].append(std::move(entry));
        }
    }

    AIBusiness::~AIBusiness() = default;

    AIBusiness::Turn::Turn(AIBusiness &business, const SendMessageRequest &request)
        : operation(business, request.chat_session_id()),
          session(business._data.ReadReady(request.chat_session_id(), request.user_id()))
    {
    }

    AIBusiness::Operation::Operation(AIBusiness &business, std::string session_id)
        : owner(business), id(std::move(session_id))
    {
        // 互斥锁只保护操作标记，同一个会话一次只能有一项变更或一轮回复。
        std::lock_guard guard(owner._state_mutex);
        if (!owner._busy.insert(id).second)
            throw Chat2DataException(ErrorCode::AI_SESSION_BUSY);
    }

    AIBusiness::Operation::~Operation()
    {
        std::lock_guard guard(owner._state_mutex);
        owner._busy.erase(id);
    }

    void AIBusiness::Recover()
    {
        // 建到一半或删到一半的会话在启动时都走同一个清理流程。
        const auto sessions = _data.ListUnfinished();
        INF("AI 会话恢复开始处理，会话数量 {}", sessions.size());
        for (const auto &session : sessions)
        {
            auto transaction = _data.Begin();
            auto row = _data.LockOwned(session.userId, session.chatSessionId);
            EraseSession(*row, transaction, Utils::GenerateUUID());
        }
        INF("AI 会话恢复完成，会话数量 {}", sessions.size());
    }

    void AIBusiness::GetModels(GetModelsResult &result)
    {
        const auto catalog = _data.ReadModels(_catalog);
        for (const auto &model : catalog["models"])
        {
            auto &entry = *result.add_model_list();
            entry.set_model_config_id(model["configId"].asString());
            entry.set_model_name(model["name"].asString());
            entry.set_model_desc(model["description"].asString());
        }
    }

    const modelBridge::ModelConfig &AIBusiness::Model(const std::string &id) const
    {
        const auto found = std::find_if(_models.begin(), _models.end(), [&](const auto &model)
                                        { return model.configId == id; });
        if (found == _models.end())
            throw Chat2DataException(ErrorCode::AI_MODEL_UNAVAILABLE);
        return *found;
    }

    void AIBusiness::CreateSession(const CreateChatSessionRequest &request, CreateChatSessionResult &result)
    {
        const auto &model = Model(request.model_config_id());
        if (!Utils::IsValidUtf8Length(request.title(), 255))
            throw Chat2DataException(ErrorCode::AI_INVALID_INPUT);

        ChatSessionEntity row;
        row.chatSessionId = modelBridge::SessionManager::generateSessionId();
        row.userId = request.user_id();
        row.sessionType = Scene(request.session_type());
        row.modelName = ModelName(model);
        row.status = "creating";
        // 先保存同一个 ID，进程重新启动时按它收尾两边的创建记录。
        {
            auto transaction = _data.Begin();
            _data.Insert(row);
            transaction.commit();
        }
        // ModelBridge 保存模型配置、标题和消息，使用 MySQL 中登记的会话 ID。
        modelBridge::Session session;
        session.sessionId = row.chatSessionId;
        session.userId = row.userId;
        session.modelConfigId = model.configId;
        session.title = request.title();
        session.createdAt = session.updatedAt = modelBridge::currentTimeMillis();
        _storage->createSession(session);

        // 两边记录都已写入后才对列表和历史开放会话。
        auto transaction = _data.Begin();
        row.status = "ready";
        _data.Update(row);
        transaction.commit();

        result.set_chat_session_id(row.chatSessionId);
        result.set_model_config_id(model.configId);
        result.set_model_name(row.modelName);
        INF("AI 会话创建完成，请求 ID {}，会话 ID {}", request.request_id(), row.chatSessionId);
    }

    void AIBusiness::GetSessions(const std::string &user, GetSessionsResult &result)
    {
        // MySQL 确定用户能看到的会话，ModelBridge 提供标题和更新时间。
        const auto records = _data.ListReady(user);
        std::unordered_map<std::string, const ChatSessionEntity *> by_id;
        for (const auto &row : records)
            if (row.userId == user)
                by_id.emplace(row.chatSessionId, &row);

        // ModelBridge 已按活动时间倒序、同一时间按 ID 升序返回摘要。
        for (const auto &session : _sessions->getSessions(user))
        {
            const auto found = by_id.find(session.sessionId);
            if (found == by_id.end())
                continue;
            // 读取摘要期间，另一请求可能已完成删除。
            const auto messages = _sessions->getMessages(session.sessionId);
            if (!messages)
                continue;
            const auto &record = *found->second;
            auto &entry = *result.add_chat_session_lists();
            entry.set_chat_session_id(session.sessionId);
            const auto current = std::find_if(_models.begin(), _models.end(), [&](const auto &model)
                                              { return model.configId == session.modelConfigId; });
            entry.set_model_name(current == _models.end() ? record.modelName : ModelName(*current));
            entry.set_session_type(Scene(record.sessionType));
            entry.set_title(session.title);
            entry.set_created_at(session.createdAt);
            entry.set_updated_at(session.updatedAt);
            for (const auto &message : *messages)
            {
                if (!IsVisible(message.role))
                    continue;
                entry.set_message_count(entry.message_count() + 1);
                // 首条用户消息内容作为列表摘要，默认为消息的前20个字符
                if (message.role == modelBridge::MessageRole::User && entry.first_user_message_content().empty())
                    entry.set_first_user_message_content(std::string(Utils::Utf8Prefix(message.content, 20)));
            }
            if (entry.title().empty())
                entry.set_title(entry.first_user_message_content());
        }
    }

    void AIBusiness::GetHistory(const GetSessionHistoryRequest &request, GetSessionHistoryResult &result)
    {
        CheckId(request.chat_session_id(), 128);
        const auto row = _data.ReadReady(request.chat_session_id(), request.user_id());
        result.set_session_type(Scene(row.sessionType));
        if (!row.fileId.null())
            result.set_file_id(row.fileId.get());
        if (!row.dbConnectionInfo.null())
            result.set_db_connection_info(row.dbConnectionInfo.get());
        // 每轮的工具结果紧跟助手回答。遇到下一条用户消息时结束上一轮关联
        AIHistoryMessage *reply = nullptr;
        const auto snapshot = ReadSession(row.chatSessionId);
        result.set_model_config_id(snapshot.modelConfigId);
        for (const auto &message : snapshot.messages)
        {
            // 将工具调用结果单独作为一条可见消息，便于前端展示和用户确认
            if (message.role == modelBridge::MessageRole::Tool && reply)
            {
                const auto data = Utils::ParseJsonObject(message.content);
                auto &tool = *reply->add_tool_activities();
                tool.set_id(message.toolCallId);
                tool.set_tool_name(message.toolName);
                tool.set_description(Utils::ReadJsonString(data, "description"));
                tool.set_status(Utils::ReadJsonString(data, "status"));
                tool.set_result(Utils::ReadJsonString(data, "result"));
                tool.set_duration_ms(data["durationMs"].asUInt());
                continue;
            }
            if (!IsVisible(message.role))
                continue;
            auto &entry = *result.add_message_list();
            entry.set_id(message.messageId);
            entry.set_timestamp(message.createdAt);
            entry.set_role(modelBridge::roleName(message.role));
            reply = message.role == modelBridge::MessageRole::Assistant ? &entry : nullptr;
            if (reply)
            {
                const auto current = std::find_if(_models.begin(), _models.end(), [&](const auto &model)
                                                  { return model.configId == message.modelConfigId; });
                entry.set_model_name(current == _models.end() ? message.modelName : ModelName(*current));
            }
            if (reply && row.sessionType != "plain")
            {
                const auto data = Utils::ParseJsonObject(message.content);
                entry.set_content(data["content"].asString());
                if (data.isMember("analysisResult"))
                    *entry.mutable_analysis_result() = DecodeAIAnalysis(data["analysisResult"]);
            }
            else
                entry.set_content(message.content);
        }
    }

    void AIBusiness::BindFile(const UpdateSessionFileRequest &request)
    {
        CheckId(request.chat_session_id(), 128);
        CheckId(request.file_id(), 32);
        const Operation operation(*this, request.chat_session_id());
        auto transaction = _data.Begin();
        const auto row = _data.LockOwned(request.user_id(), request.chat_session_id());
        if (row->status != "ready" || row->sessionType != "excel")
            throw Chat2DataException(ErrorCode::AI_SESSION_UNAVAILABLE);
        // 文件行锁覆盖归属校验和会话更新，文件状态变更会与关联写入串行。
        _data.CheckExcelFile(request.user_id(), request.file_id());
        if (row->fileId.null() || row->fileId.get() != request.file_id())
        {
            // 允许初次绑定和空会话换文件，有历史时继续使用原文件解释消息。
            if (!row->fileId.null() && !ReadMessages(row->chatSessionId).empty())
                throw Chat2DataException(ErrorCode::AI_INVALID_INPUT);
            row->fileId = request.file_id();
            _data.Update(*row);
        }
        transaction.commit();
    }

    void AIBusiness::EraseSession(ChatSessionEntity &session, odb::transaction &transaction,
                                  const std::optional<std::string> &release_request_id)
    {
        // 先提交删除状态，后续回填和新的问答只能读到 deleting。
        _data.MarkDeleting(session);
        transaction.commit();

        // 删除会话时一并撤销尚待用户确认的写入计划
        TakeWrite(session.chatSessionId);
        // 从已锁定的会话取得文件归属。释放失败时保留 deleting 记录和消息，供重试或重启恢复。
        if (release_request_id && session.sessionType == "excel" && !session.fileId.null())
        {
            if (!_dependencies.release_excel)
                throw Chat2DataException(ErrorCode::AI_DEPENDENCY_FAILED);
            ReleaseExcelSessionRequest request;
            request.set_request_id(*release_request_id);
            request.set_user_id(session.userId);
            request.set_file_id(session.fileId.get());
            request.set_chat_session_id(session.chatSessionId);
            const auto response = _dependencies.release_excel(request);
            if (response.request_id() != request.request_id() || response.error_code() != 0)
            {
                WRN("释放 Excel 会话副本失败，请求 ID {}，会话 ID {}，下游错误码 {}",
                    request.request_id(), session.chatSessionId, response.error_code());
                throw Chat2DataException(ErrorCode::AI_DEPENDENCY_FAILED);
            }
            INF("释放 Excel 会话副本完成，请求 ID {}，会话 ID {}，文件 ID {}", request.request_id(), session.chatSessionId, request.file_id());
        }

        // 副本清理完成后，再依次删除历史消息和业务会话。
        _sessions->deleteSession(session.chatSessionId);
        auto deletion = _data.Begin();
        _data.Delete(session);
        deletion.commit();
        INF("AI 会话清理完成，会话 ID {}，会话类型 {}", session.chatSessionId, session.sessionType);
    }

    void AIBusiness::DeleteSession(const DeleteSessionRequest &request)
    {
        const auto &id = request.chat_session_id();
        CheckId(id, 128);
        const Operation operation(*this, id);
        auto transaction = _data.Begin();
        const auto row = _data.LockOwned(request.user_id(), id);
        if (row->status == "creating") // 如果还在创建中，抛出异常
            throw Chat2DataException(ErrorCode::AI_SESSION_UNAVAILABLE);
        EraseSession(*row, transaction, request.request_id());
    }

    void AIBusiness::DeleteFileSessions(const std::string &user, const std::string &file)
    {
        CheckId(file, 32);
        for (const auto &record : _data.ListFile(user, file))
        {
            const Operation operation(*this, record.chatSessionId);
            auto transaction = _data.Begin();
            const auto row = _data.Lock(record.chatSessionId); // 按照会话 ID 锁定，避免重复删除同一条记录
            const bool matches = row && row->userId == user && row->sessionType == "excel" && !row->fileId.null() && row->fileId.get() == file;
            if (matches)
                EraseSession(*row, transaction, std::nullopt);
            else
                transaction.commit();
        }
    }

    std::unique_ptr<AIBusiness::Turn> AIBusiness::BeginTurn(const SendMessageRequest &request)
    {
        CheckId(request.chat_session_id(), 128);
        if (request.message().empty() || request.action() != AI_MESSAGE_ACTION_CHAT)
            throw Chat2DataException(ErrorCode::AI_INVALID_INPUT);
        return std::make_unique<Turn>(*this, request);
    }

    std::optional<AIBusiness::PendingWrite> AIBusiness::TakeWrite(const std::string &id, std::optional<std::string_view> confirmation)
    {
        std::lock_guard guard(_state_mutex);
        const auto plan = _writes.find(id);
        // 迟到的确认只匹配自己的编号，当前的新计划继续等待确认
        if (plan == _writes.end() || (confirmation && plan->second.id != *confirmation))
            return std::nullopt;
        auto entry = _writes.extract(plan);
        return std::move(entry.mapped());
    }

    void AIBusiness::RememberWrite(const std::string &id, PendingWrite write)
    {
        std::lock_guard guard(_state_mutex);
        _writes.insert_or_assign(id, std::move(write));
    }

    void AIBusiness::RememberTable(const ChatSessionEntity &session, const std::string &table)
    {
        // 历史页只需要展示上次使用的表名，连接 ID 由本轮请求提供。
        Json::Value info(Json::objectValue);
        info["tableName"] = table;
        const auto display = modelBridge::compactJson(info);
        if (!session.dbConnectionInfo.null() && session.dbConnectionInfo.get() == display)
            return;
        auto transaction = _data.Begin();
        auto row = _data.LockOwned(session.userId, session.chatSessionId);
        row->dbConnectionInfo = display;
        _data.Update(*row);
        transaction.commit();
    }

    modelBridge::Session AIBusiness::ReadSession(const std::string &id) const
    {
        auto session = _sessions->getSession(id);
        if (!session)
            throw Chat2DataException(ErrorCode::AI_SESSION_UNAVAILABLE);
        return std::move(*session);
    }

    std::vector<modelBridge::Message> AIBusiness::ReadMessages(const std::string &id) const
    {
        auto messages = _sessions->getMessages(id);
        if (!messages)
            throw Chat2DataException(ErrorCode::AI_SESSION_UNAVAILABLE);
        return std::move(*messages);
    }

    std::string AIBusiness::Commit(const ChatSessionEntity &session, modelBridge::Session &model_session,
                                   const modelBridge::ModelConfig &model, const std::string &question,
                                   const std::string &answer, const AIAnalysisResult *analysis,
                                   const AIToolActivity *tool)
    {
        // 只有带可见正文的问答才能写入历史，空白回复按模型失败处理。
        if (Utils::TrimAsciiWhitespace(answer).empty())
            throw Chat2DataException(ErrorCode::AI_MODEL_FAILED);

        using namespace modelBridge;
        Message user;
        user.role = MessageRole::User;
        user.content = question;
        Message assistant;
        assistant.role = MessageRole::Assistant;
        assistant.messageId = SessionManager::generateMessageId();
        assistant.content = answer;
        if (session.sessionType != "plain")
        {
            // 数据场景把正文与可选图表存为一个对象，历史接口可分别恢复两者。
            Json::Value data(Json::objectValue);
            data["content"] = answer;
            if (analysis)
                data["analysisResult"] = EncodeAIAnalysis(*analysis);
            assistant.content = modelBridge::compactJson(data);
        }
        // 仅发邮件时同一事务保存问答和工具结果，完成帧引用这条助手消息。
        std::vector<Message> messages{user, assistant};
        if (tool)
            messages.push_back(ToolMessage(*tool));
        if (!_sessions->addMessages(session.chatSessionId, std::move(messages), model, model_session.generation))
            throw Chat2DataException(ErrorCode::AI_PERSISTENCE_FAILED);
        if (model_session.title.empty())
        {
            try
            {
                // 首轮取本次问题，重试保存标题时沿用快照里的首条用户消息。
                const auto &history = model_session.messages;
                const auto first = std::find_if(history.begin(), history.end(), [](const auto &message)
                                                { return message.role == MessageRole::User; });
                const auto &initial = first == history.end() ? question : first->content;
                model_session.title = Utils::Utf8Prefix(initial, 20);
                _sessions->updateSessionTitle(session.chatSessionId, model_session.title);
            }
            catch (const std::exception &)
            {
                WRN("AI 会话标题保存失败，会话 ID {}，错误码 {}", session.chatSessionId, static_cast<int>(ErrorCode::AI_PERSISTENCE_FAILED));
            }
        }
        return assistant.messageId;
    }

    void AIBusiness::SaveTool(const std::string &session_id, const modelBridge::ModelConfig &model, const AIToolActivity &activity)
    {
        // 组合请求已经保存分析，本轮操作权保证工具记录紧跟这条回答
        if (!_sessions->addMessages(session_id, {ToolMessage(activity)}, model))
            throw Chat2DataException(ErrorCode::AI_PERSISTENCE_FAILED);
    }
}

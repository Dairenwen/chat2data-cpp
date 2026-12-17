#pragma once

#include "aiData.hpp"
#include "aiService.pb.h"
#include "dbService.pb.h"
#include "fileService.pb.h"
#include "notifyService.pb.h"
#include "userService.pb.h"

#include "Common.hpp"

#include <functional>
#include <mutex>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace modelBridge
{
    class DataManager;
    class SessionManager;
}

namespace chat2data
{
    // 依赖按现有协议交接，当前进程通过注入方式开展独立验证。
    struct AIDependencies
    {
        // 获取文件导入后的实际表名。
        std::function<chat2Data::GetWorksheetDBTablesResponse(const chat2Data::GetWorksheetDBTablesRequest &)> worksheets;
        // 获取多工作表的原名和顺序。
        std::function<chat2Data::PreviewExcelResponse(const chat2Data::PreviewExcelRequest &)> preview;
        // 查询当前连接有权访问的表。
        std::function<chat2Data::ListTablesResponse(const chat2Data::ListTablesRequest &)> tables;
        // 取得所选表的可见列及主键信息。
        std::function<chat2Data::GetTableStructResponse(const chat2Data::GetTableStructRequest &)> schema;
        // 从当前表范围读取少量样本。
        std::function<chat2Data::GetSampleDataResponse(const chat2Data::GetSampleDataRequest &)> sample;
        // 执行查询或向工作副本写入已经确认的操作，空响应表示没有收到可核对的回执，数据库已返回的错误通过响应码传递
        std::function<chat2Data::ExecuteSQLResponse(const chat2Data::ExecuteSQLRequest &)> execute;
        // 单独删除 Excel 会话时释放该会话的全部工作副本。
        std::function<chat2Data::ReleaseExcelSessionResponse(const chat2Data::ReleaseExcelSessionRequest &)> release_excel;
        // 以登录会话取得当前用户的注册邮箱。
        std::function<chat2Data::GetUserInfoResponse(const chat2Data::GetUserInfoRequest &)> user;
        // 返回一次分析邮件的实际投递状态。
        std::function<chat2Data::SendEmailResponse(const chat2Data::SendEmailRequest &)> mail;
    };

    using AITextSink = std::function<void(const std::string &)>;
    using AIModelRunner = std::function<std::string(const modelBridge::ModelConfig &, const std::string &, const std::string &, const std::vector<modelBridge::Tool> &, const AITextSink &)>;
    using AIFrameSink = std::function<void(const chat2Data::SendMessageFrame &)>;

    // 从服务端配置文件读取可用模型，校验调用所需的地址和认证设置
    std::vector<modelBridge::ModelConfig> LoadAIModels(const std::string &path);

    // 编排 AI 会话、模型对话和已授权数据操作
    class AIBusiness
    {
        struct Operation
        {
            // 登记该会话正在操作，结束时自动移除登记
            Operation(AIBusiness &business, std::string session_id);
            ~Operation();
            Operation(const Operation &) = delete;
            Operation &operator=(const Operation &) = delete;

            AIBusiness &owner; // 保存操作登记的业务实例。
            std::string id;    // 本次独占的聊天会话 ID。
        };

    public:
        struct Turn
        {
            // 先取得操作权，再读取会话；流式回复结束时随 Turn 自动释放。
            Turn(AIBusiness &business, const chat2Data::SendMessageRequest &request);

        private:
            friend class AIBusiness;
            Operation operation;       // 从握手到业务完成期间持有的会话操作权。
            ChatSessionEntity session; // 取得操作权后读到的会话元数据。
        };

        /**
         * @brief 构建 AI 业务对象，并将持久化存储交给 ModelBridge 会话管理器。
         * @param dependencies 文件、数据库、用户和通知能力的注入入口。
         * @param runner 模型调用入口，省略时使用本进程的 ModelBridge Provider。
         */
        AIBusiness(AIData data, std::shared_ptr<modelBridge::DataManager> storage, std::vector<modelBridge::ModelConfig> models, AIDependencies dependencies = {}, AIModelRunner runner = {});
        ~AIBusiness();

        // 在开始接收 RPC 前完成上次中断的会话操作。
        void Recover();
        // 读取公开模型目录，返回配置 ID、模型展示名和说明。
        void GetModels(chat2Data::GetModelsResult &result);
        // 用同一个 ID 创建业务记录和模型会话，完成后返回会话信息。
        void CreateSession(const chat2Data::CreateChatSessionRequest &request, chat2Data::CreateChatSessionResult &result);
        // 按活动时间列出当前用户的就绪会话和可见消息摘要。
        void GetSessions(const std::string &user, chat2Data::GetSessionsResult &result);
        // 校验归属后返回可见消息，并恢复关联文件及图表。
        void GetHistory(const chat2Data::GetSessionHistoryRequest &request, chat2Data::GetSessionHistoryResult &result);
        // 将已就绪的本人 Excel 文件绑定到会话。
        void BindFile(const chat2Data::UpdateSessionFileRequest &request);
        // 删除指定用户的一条会话及其历史消息。
        void DeleteSession(const chat2Data::DeleteSessionRequest &request);
        // 清理归属于指定 Excel 文件的会话，供整文件删除使用。
        void DeleteFileSessions(const std::string &user, const std::string &file);
        // 握手前校验归属并取得该会话的操作权。
        std::unique_ptr<Turn> BeginTurn(const chat2Data::SendMessageRequest &request);
        /**
         * @brief 处理本轮用户消息，并向调用方写出正文、图表和完成帧。
         * @param turn 握手前取得的会话快照和操作权。
         * @param output 按顺序接收每个业务帧。
         * @param check_open 在调用下游前核对连接和本轮预算。
         */
        void Send(const chat2Data::SendMessageRequest &request, const Turn &turn, const AIFrameSink &output, const std::function<void()> &check_open);

    private:
        struct DataScope
        {
            std::string connection; // 普通数据库连接 ID，Excel 场景为 excel_default。
            std::string file;       // Excel 业务文件 ID，普通数据库场景为空。
            std::string table;      // 发送给数据库的原表名或工作表实际表名。
            std::string label;      // 给模型和用户看的表名或工作表原名。
        };

        struct PendingWrite
        {
            std::string id;                         // 在确认消息中填写的计划编号。
            std::string table;                      // 确认时核对 DB 当前选定的表。
            chat2Data::ExecuteSQLRequest statement; // 原登录会话、数据范围和已校验的参数化 SQL。
        };

        // 根据持久会话的模型配置 ID 获取当前可用配置。
        const modelBridge::ModelConfig &Model(const std::string &id) const;
        // 单条会话与启动恢复传入清理请求 ID，整文件删除由 DropTableExcel 统一释放副本。
        void EraseSession(ChatSessionEntity &session, odb::transaction &transaction,
                          const std::optional<std::string> &release_request_id);
        // 取走待确认计划。确认时按计划编号匹配，新问题和删除会话时直接清除。
        std::optional<PendingWrite> TakeWrite(const std::string &id, std::optional<std::string_view> confirmation = std::nullopt);
        // 保存本轮写入计划，替换当前会话之前的待确认操作。
        void RememberWrite(const std::string &id, PendingWrite write);
        // 保存最近核对过的 DB 表名，供历史页面展示。
        void RememberTable(const ChatSessionEntity &session, const std::string &table);
        // 一次读取 ModelBridge 的会话信息、操作版本和消息快照。
        modelBridge::Session ReadSession(const std::string &id) const;
        // 读取 ModelBridge 按顺序保存的消息。
        std::vector<modelBridge::Message> ReadMessages(const std::string &id) const;
        // 保存一轮可见问答、可选图表和工具结果，返回助手消息 ID。
        std::string Commit(const ChatSessionEntity &session, modelBridge::Session &model_session,
                           const modelBridge::ModelConfig &model, const std::string &question,
                           const std::string &answer, const chat2Data::AIAnalysisResult *analysis = nullptr,
                           const chat2Data::AIToolActivity *tool = nullptr);
        // 为已提交的分析回答追加本轮工具结果。
        void SaveTool(const std::string &session_id, const modelBridge::ModelConfig &model, const chat2Data::AIToolActivity &activity);
        // 根据场景确定实际访问范围，工作表有歧义时交回澄清文本。
        // check_open 用于在读取多工作表和请求模型之间确认本轮仍在进行。
        DataScope SelectData(const chat2Data::SendMessageRequest &request, const ChatSessionEntity &session,
                             const modelBridge::ModelConfig &model, const Json::Value &context, std::string &clarification,
                             const std::function<void()> &check_open);
        // 消费指定编号的计划，核对登录会话和数据范围后执行一次写入。
        std::string ExecuteWrite(const chat2Data::SendMessageRequest &request, const ChatSessionEntity &session, std::string_view confirmation);
        // 注册邮件工具，发送开始帧并返回实际执行状态。工具未运行时 ID 为空。
        chat2Data::AIToolActivity SendMail(const chat2Data::SendMessageRequest &request,
                                           const modelBridge::ModelConfig &model, const std::string &title,
                                           const std::string &analysis, const AIFrameSink &output,
                                           const std::function<void()> &check_open);

        AIData _data;
        std::shared_ptr<modelBridge::DataManager> _storage;
        std::unique_ptr<modelBridge::SessionManager> _sessions;
        std::vector<modelBridge::ModelConfig> _models;
        Json::Value _catalog; // 公开模型目录，供前端选择模型时使用
        AIDependencies _dependencies;
        AIModelRunner _run_model;
        std::mutex _state_mutex;
        std::unordered_set<std::string> _busy; // 互斥锁保护的会话操作登记
        std::unordered_map<std::string, PendingWrite> _writes;
    };
}

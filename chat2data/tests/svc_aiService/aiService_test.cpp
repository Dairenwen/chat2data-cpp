#include <brpc/server.h>

#include "aiBusiness.hpp"
#include "aiPlan.hpp"
#include "aiServiceImpl.hpp"
#include "DataManager.hpp"
#include "SessionManager.hpp"
#include "errorHandler.hpp"
#include "utils.hpp"

#include "../svc_userService/testSupport.hpp"

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <condition_variable>
#include <filesystem>

namespace
{
    using namespace chat2data;
    using namespace chat2Data;

    template <typename Request>
    void Identify(Request &request, const std::string &user = "owner")
    {
        request.set_request_id("ai-test-request");
        request.set_session_id("login-session");
        request.set_user_id(user);
    }

    template <typename Response, typename Request>
    Response Success(const Request &request)
    {
        Response response;
        response.set_request_id(request.request_id());
        return response;
    }

    class FrameCollector : public brpc::StreamInputHandler
    {
    public:
        bool Wait()
        {
            std::unique_lock lock(mutex);
            return finished.wait_for(lock, std::chrono::seconds(5), [&] { return closed; });
        }

        int on_received_messages(brpc::StreamId, butil::IOBuf *const messages[], std::size_t size) override
        {
            std::lock_guard lock(mutex);
            for (std::size_t i = 0; i < size; ++i)
            {
                SendMessageFrame frame;
                if (!frame.ParseFromString(messages[i]->to_string()))
                    return -1;
                frames.push_back(std::move(frame));
            }
            return 0;
        }

        void on_idle_timeout(brpc::StreamId) override {}
        void on_closed(brpc::StreamId) override
        {
            std::lock_guard lock(mutex);
            closed = true;
            finished.notify_all();
        }

        std::vector<SendMessageFrame> frames;

    private:
        std::mutex mutex;
        std::condition_variable finished;
        bool closed = false;
    };

    class AIServiceTest : public user_data_test::DataTestFixture
    {
    protected:
        void SetUp() override
        {
            database = OpenMysql(FLAGS_mysql_database);
            OpenRedis();
            prefix = modelBridge::SessionManager::generateSessionId();
            ASSERT_NO_FATAL_FAILURE(TemporaryTable(AI_SCHEMA));
            // Excel 文件归属与状态检查走真实 ODB 临时表。
            ASSERT_NO_FATAL_FAILURE(TemporaryTable(AI_FILE_SCHEMA, true));
            directory = std::filesystem::temp_directory_path() / ("chat2data-ai-" + prefix);
            ASSERT_TRUE(std::filesystem::create_directory(directory));
            storage = std::make_shared<modelBridge::DataManager>((directory / "history.db").string());
            keys.push_back("ai:" + prefix + ":models");
        }

        void TearDown() override
        {
            service.reset();
            business.reset();
            storage.reset();
            if (!directory.empty())
                std::filesystem::remove_all(directory);
            user_data_test::DataTestFixture::TearDown();
        }

        void TemporaryTable(const char *path, bool first_only = false)
        {
            std::ifstream input(path);
            ASSERT_TRUE(input.good());
            std::string sql((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            const auto table = sql.find("CREATE TABLE");
            ASSERT_NE(std::string::npos, table);
            sql.replace(table, 12, "CREATE TEMPORARY TABLE");
            if (first_only)
                sql.resize(sql.find(';', table) + 1);
            odb::transaction transaction(database->begin());
            std::size_t start = 0;
            for (auto end = sql.find(';'); end != std::string::npos; end = sql.find(';', start))
            {
                transaction.connection().execute(sql.substr(start, end - start));
                start = end + 1;
            }
            transaction.commit();
        }

        void Start(bool use_ollama = false, bool multiple_models = false)
        {
            AIDependencies deps;
            deps.release_excel = [this](const auto &request)
            {
                releases.push_back(request);
                auto response = Success<ReleaseExcelSessionResponse>(request);
                response.set_error_code(static_cast<int>(release_error));
                return response;
            };
            deps.tables = [](const auto &request)
            {
                auto response = Success<ListTablesResponse>(request);
                response.mutable_result()->add_table_list("orders");
                return response;
            };
            deps.worksheets = [this](const auto &request)
            {
                auto response = Success<GetWorksheetDBTablesResponse>(request);
                if (!single_sheet)
                    response.mutable_result()->add_worksheet_db_tables("sheet_first");
                response.mutable_result()->add_worksheet_db_tables("sheet_sales");
                return response;
            };
            deps.preview = [](const auto &request)
            {
                EXPECT_EQ(1, request.page_size());
                EXPECT_TRUE(request.sheet_name().empty());
                auto response = Success<PreviewExcelResponse>(request);
                auto *sheets = response.mutable_result()->mutable_excel_data();
                sheets->add_sheets()->set_name("员工");
                sheets->add_sheets()->set_name("销量");
                return response;
            };
            deps.schema = [this](const auto &request)
            {
                auto response = Success<GetTableStructResponse>(request);
                if (schema_error != ErrorCode::SUCCESS)
                {
                    response.set_error_code(static_cast<int>(schema_error));
                    return response;
                }
                if (use_references)
                {
                    response.mutable_result()->set_row_count(5);
                    auto *field = response.mutable_result()->add_references();
                    field->set_column("category");
                    field->set_parent_table("products");
                    field->set_parent_column("id");
                    field->set_complete(complete_keys);
                    field->add_keys(1);
                    field->add_keys(3);
                }
                auto *table = response.mutable_result()->mutable_table_schema();
                table->set_table_name(request.table_name());
                table->add_column_info()->set_name("category");
                table->add_column_info()->set_name("qty");
                return response;
            };
            deps.sample = [](const auto &request)
            {
                EXPECT_EQ(5U, request.limit());
                auto response = Success<GetSampleDataResponse>(request);
                response.mutable_result();
                return response;
            };
            deps.execute = [this](const auto &request)
            {
                calls.push_back(request);
                if (missing_sql_response)
                    return ExecuteSQLResponse{};
                auto response = Success<ExecuteSQLResponse>(request);
                if (request.sql().compare(0, 6, "SELECT") != 0)
                {
                    if (write_error != ErrorCode::SUCCESS)
                        response.set_error_code(static_cast<int>(write_error));
                    else
                        response.mutable_result()->set_affected_rows(1);
                    return response;
                }
                auto &result = *response.mutable_result();
                result.set_is_query(true);
                result.add_columns("category");
                result.add_columns("total");
                auto *row = result.add_rows();
                row->add_cells("配件");
                row->add_cells("12");
                return response;
            };
            deps.user = [](const auto &request)
            {
                EXPECT_EQ("login-session", request.session_id());
                auto response = Success<GetUserInfoResponse>(request);
                response.mutable_user_info()->set_user_id("owner");
                response.mutable_user_info()->set_email("owner@example.test");
                return response;
            };
            deps.mail = [this](const auto &request)
            {
                mail.push_back(request);
                auto response = Success<SendEmailResponse>(request);
                response.set_error_code(static_cast<int>(mail_error));
                return response;
            };

            modelBridge::ModelConfig model;
            model.configId = "example";
            model.model.modelName = "test-model";
            AIModelRunner run = [this](const auto &, const std::string &system, const std::string &input,
                                    const auto &tools, const AITextSink &sink) -> std::string
            {
                if (!tools.empty())
                {
                    EXPECT_EQ("send_latest_analysis_email", tools.at(0).name);
                    const auto first = tools.at(0).execute("{}");
                    EXPECT_EQ(first, tools.at(0).execute("{}"));
                    return first;
                }
                if (system.find("intent") != std::string::npos)
                {
                    if (input.find("发送给我") != std::string::npos)
                        return R"({"intent":"analyze_and_send"})";
                    if (input.find("发到我的邮箱") != std::string::npos ||
                        input.find("发到我的电子信箱") != std::string::npos)
                        return R"({"intent":"send"})";
                    return R"({"intent":"none"})";
                }
                if (system.find("名单") != std::string::npos)
                {
                    worksheet_input = Utils::ParseJsonObject(input);
                    return R"({"worksheet":"销量"})";
                }
                if (system.find("读写计划") != std::string::npos)
                {
                    planning_input = Utils::ParseJsonObject(input);
                    return plan;
                }
                const bool analysis = system.find("数据分析助手") != std::string::npos;
                summarized = summarized || analysis;
                if (analysis)
                    summary_input = input;
                const std::string answer = analysis ? summary : "你好，欢迎使用。";
                if (sink)
                    sink(answer);
                return answer;
            };

            // 仅显式运行本地模型测试时使用真实 Provider，数据执行和邮件投递仍使用测试依赖。
            if (use_ollama)
            {
                model = LoadAIModels("ai-models.json").front();
                ASSERT_EQ(modelBridge::ApiProtocol::Ollama, model.model.protocol);
                run = {};
            }
            model_id = model.configId;
            std::vector<modelBridge::ModelConfig> models{model};
            if (multiple_models)
            {
                model.configId = "alternative";
                model.model.modelName = "second-model";
                models.push_back(model);
            }
            business = std::make_unique<AIBusiness>(AIData(database, redis, prefix), storage,
                std::move(models), std::move(deps), std::move(run));
            business->Recover();
            service = std::make_unique<AIServiceImpl>(*business, std::chrono::seconds(10));
        }

        std::string Create(AIChatSessionType scene)
        {
            CreateChatSessionRequest request;
            Identify(request);
            request.set_model_config_id(model_id);
            request.set_session_type(scene);
            CreateChatSessionResponse response;
            service->CreateSession(nullptr, &request, &response, nullptr);
            EXPECT_EQ(0, response.error_code());
            const auto id = response.result().chat_session_id();
            keys.push_back("ai:" + prefix + ":session:" + id);
            return id;
        }

        GetSessionHistoryResponse History(const std::string &id, const std::string &user = "owner")
        {
            GetSessionHistoryRequest request;
            Identify(request, user);
            request.set_chat_session_id(id);
            GetSessionHistoryResponse response;
            service->GetSessionHistory(nullptr, &request, &response, nullptr);
            return response;
        }

        SendMessageRequest Question(const std::string &id, const std::string &text, bool database = false)
        {
            SendMessageRequest request;
            Identify(request);
            request.set_chat_session_id(id);
            request.set_message(text);
            if (database)
            {
                request.mutable_database()->set_connection_id("db-connection");
                request.mutable_database()->set_table_name("orders");
            }
            return request;
        }

        std::vector<SendMessageFrame> Send(const SendMessageRequest &request)
        {
            const auto turn = business->BeginTurn(request);
            std::vector<SendMessageFrame> frames;
            business->Send(request, *turn, [&](const auto &frame) { frames.push_back(frame); }, [] {});
            EXPECT_FALSE(frames.empty());
            EXPECT_TRUE(frames.back().has_completed());
            return frames;
        }

        std::string Text(const std::vector<SendMessageFrame> &frames)
        {
            std::string result;
            for (const auto &frame : frames)
                if (frame.payload_case() == SendMessageFrame::kContent)
                    result += frame.content();
            return result;
        }

        std::string ConfirmationFromPreview(const std::string &preview)
        {
            const auto start = preview.find("确认执行 ");
            const auto end = preview.find("」。", start);
            if (end == std::string::npos)
            {
                ADD_FAILURE() << "写入预览缺少确认命令";
                return {};
            }
            return preview.substr(start, end - start);
        }

        void OpenFile(const std::string &id)
        {
            auto transaction = database->begin();
            odb::transaction lock(transaction);
            lock.connection().execute("INSERT INTO tbl_fileInfo "
                "(fileId,fileName,fileExt,fileSize,uploadTime,userId,status) "
                "VALUES ('" + id + "','demo.xlsx','xlsx',12,1,'owner','ready')");
            lock.commit();
        }

        void Bind(const std::string &id, const std::string &file)
        {
            UpdateSessionFileRequest request;
            request.set_request_id("ai-bind");
            request.set_user_id("owner");
            request.set_chat_session_id(id);
            request.set_file_id(file);
            UpdateSessionFileResponse response;
            service->UpdateSessionFile(nullptr, &request, &response, nullptr);
            EXPECT_EQ(0, response.error_code());
        }

        std::filesystem::path directory;
        std::shared_ptr<modelBridge::DataManager> storage;
        std::unique_ptr<AIBusiness> business;
        std::unique_ptr<AIServiceImpl> service;
        std::vector<ExecuteSQLRequest> calls;
        std::vector<ReleaseExcelSessionRequest> releases;
        ErrorCode release_error = ErrorCode::SUCCESS;
        std::string model_id;
        Json::Value worksheet_input;
        std::vector<SendEmailRequest> mail;
        std::string plan = R"({"operation":"select","select":[{"column":"category"},{"column":"qty","aggregate":"sum","alias":"total"}],"groupBy":["category"],"chart":{"type":"bar","title":"销量","nameColumn":"category","valueColumn":"total"}})";
        std::string summary = "配件共有 12 件。";
        std::string summary_input;
        bool summarized = false;
        Json::Value planning_input;
        bool use_references = false;
        bool complete_keys = true;
        bool single_sheet = false;
        bool missing_sql_response = false;
        ErrorCode write_error = ErrorCode::SUCCESS;
        ErrorCode schema_error = ErrorCode::SUCCESS;
        ErrorCode mail_error = ErrorCode::SUCCESS;
    };

    // 同一会话切换模型后，旧回答保留原模型，后续未指定模型的请求沿用新模型。
    TEST_F(AIServiceTest, SwitchModelWithinSession)
    {
        Start(false, true);
        const auto id = Create(AI_CHAT_SESSION_TYPE_PLAIN);
        Send(Question(id, "第一轮"));
        auto next = Question(id, "第二轮");
        next.set_model_config_id("alternative");
        Send(next);
        Send(Question(id, "第三轮"));

        const auto history = History(id);
        ASSERT_EQ(6, history.result().message_list_size());
        EXPECT_EQ("alternative", history.result().model_config_id());
        EXPECT_EQ("test-model", history.result().message_list(1).model_name());
        EXPECT_EQ("second-model", history.result().message_list(3).model_name());
        EXPECT_EQ("second-model", history.result().message_list(5).model_name());
    }

    // 用真实本地 RPC 流核对先保存消息，再返回可用于恢复历史的消息 ID。
    TEST_F(AIServiceTest, ModelsPlainStreamAndSavedHistory)
    {
        Start();
        GetModelsRequest models;
        Identify(models);
        GetModelsResponse model_list;
        service->GetModels(nullptr, &models, &model_list, nullptr);
        ASSERT_EQ(1, model_list.result().model_list_size());
        EXPECT_EQ("example", model_list.result().model_list(0).model_config_id());
        EXPECT_GT(redis->ttl("ai:" + prefix + ":models"), 0);

        const auto id = Create(AI_CHAT_SESSION_TYPE_PLAIN);
        FrameCollector received;
        brpc::Server server;
        ASSERT_EQ(0, server.AddService(service.get(), brpc::SERVER_DOESNT_OWN_SERVICE));
        ASSERT_EQ(0, server.Start(0, nullptr));
        brpc::Channel channel;
        EXPECT_EQ(0, channel.Init(server.listen_address(), nullptr));
        brpc::Controller controller;
        brpc::StreamId stream;
        brpc::StreamOptions options;
        options.handler = &received;
        EXPECT_EQ(0, brpc::StreamCreate(&stream, controller, &options));

        const auto request = Question(id, "你好，你是谁？");
        SendMessageResponse response;
        AIService_Stub(&channel).SendMessage(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed());
        EXPECT_EQ(0, response.error_code());
        EXPECT_TRUE(received.Wait());
        server.Stop(0);
        service->Drain();
        server.Join();
        ASSERT_GE(received.frames.size(), 2U);

        const auto history = History(id);
        ASSERT_EQ(2, history.result().message_list_size());
        EXPECT_EQ(received.frames.back().completed().assistant_message_id(), history.result().message_list(1).id());
        EXPECT_EQ(static_cast<int>(ErrorCode::AI_SESSION_UNAVAILABLE), History(id, "another-user").error_code());
        EXPECT_GT(redis->ttl("ai:" + prefix + ":session:" + id), 0);

        GetSessionsRequest list;
        Identify(list);
        GetSessionsResponse sessions;
        service->GetSessions(nullptr, &list, &sessions, nullptr);
        ASSERT_EQ(1, sessions.result().chat_session_lists_size());
        EXPECT_EQ("你好，你是谁？", sessions.result().chat_session_lists(0).title());

        DeleteSessionRequest remove;
        Identify(remove);
        remove.set_chat_session_id(id);
        DeleteSessionResponse deleted;
        service->DeleteSession(nullptr, &remove, &deleted, nullptr);
        EXPECT_EQ(0, deleted.error_code());
        EXPECT_FALSE(storage->getSession(id));
        EXPECT_TRUE(releases.empty());
        EXPECT_EQ(0LL, redis->exists("ai:" + prefix + ":session:" + id));
    }

    // 用工作表原名选择数据，DB 请求携带实际物理表及同一聊天范围。
    TEST_F(AIServiceTest, ExcelQueriesAndDeletesAssociatedHistory)
    {
        Start();
        const std::string file = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
        OpenFile(file);
        const auto id = Create(AI_CHAT_SESSION_TYPE_EXCEL);
        const auto other = Create(AI_CHAT_SESSION_TYPE_EXCEL);
        Bind(id, file);
        Bind(other, file);
        // 模型用 Markdown 代码块包装计划时，仍应读取实际销量表并返回图表。
        plan = "```json\n" + plan + "\n```";
        const auto frames = Send(Question(id, "统计销量"));
        ASSERT_EQ(1U, calls.size());
        EXPECT_EQ("excel_default", calls.front().connection_id());
        EXPECT_EQ(id, calls.front().chat_session_id());
        EXPECT_NE(std::string::npos, calls.front().sql().find("sheet_sales"));
        EXPECT_NE(std::string::npos, Text(frames).find("12"));

        const auto history = History(id);
        ASSERT_EQ(2, history.result().message_list_size());
        const auto &analysis = history.result().message_list(1).analysis_result();
        ASSERT_EQ(1, analysis.charts_size());
        EXPECT_EQ(12, analysis.charts(0).data(0).value());
        EXPECT_EQ(file, history.result().file_id());

        // 短追问省略工作表名，选表时仍能看到上轮问题和答案。
        Send(Question(id, "再按类别统计呢？"));
        ASSERT_EQ(2U, worksheet_input["history"].size());
        EXPECT_EQ("统计销量", worksheet_input["history"][0]["content"].asString());
        EXPECT_EQ(summary, worksheet_input["history"][1]["content"].asString());

        DeleteFileChatSessionsRequest remove;
        remove.set_request_id("ai-cleanup");
        remove.set_user_id("owner");
        remove.set_file_id(file);
        DeleteFileChatSessionsResponse response;
        service->DeleteFileChatSessions(nullptr, &remove, &response, nullptr);
        EXPECT_EQ(0, response.error_code());
        EXPECT_FALSE(storage->getSession(id));
        EXPECT_FALSE(storage->getSession(other));
        EXPECT_TRUE(releases.empty());
    }

    // 单独删除时用库里的归属定位工作副本，另一个绑定同一文件的会话仍可读取。
    TEST_F(AIServiceTest, DeleteOnlyBoundExcelSession)
    {
        Start();
        const std::string file = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
        OpenFile(file);
        const auto id = Create(AI_CHAT_SESSION_TYPE_EXCEL);
        const auto other = Create(AI_CHAT_SESSION_TYPE_EXCEL);
        Bind(id, file);
        Bind(other, file);
        DeleteSessionRequest request;
        Identify(request);
        request.set_chat_session_id(id);
        DeleteSessionResponse response;
        service->DeleteSession(nullptr, &request, &response, nullptr);
        ASSERT_EQ(0, response.error_code());
        ASSERT_EQ(1U, releases.size());
        EXPECT_EQ(request.request_id(), releases.front().request_id());
        EXPECT_EQ("owner", releases.front().user_id());
        EXPECT_EQ(file, releases.front().file_id());
        EXPECT_EQ(id, releases.front().chat_session_id());
        EXPECT_FALSE(storage->getSession(id));
        EXPECT_EQ(file, History(other).result().file_id());
    }

    // 数据库暂时无法释放副本时保留历史和删除记录，启动恢复后完成清理。
    TEST_F(AIServiceTest, RecoverInterruptedExcelRelease)
    {
        Start();
        const std::string file = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
        OpenFile(file);
        const auto id = Create(AI_CHAT_SESSION_TYPE_EXCEL);
        Bind(id, file);
        Send(Question(id, "统计销量"));
        release_error = ErrorCode::DB_CLEANUP_FAILED;
        DeleteSessionRequest request;
        Identify(request);
        request.set_chat_session_id(id);
        DeleteSessionResponse response;
        service->DeleteSession(nullptr, &request, &response, nullptr);
        EXPECT_EQ(static_cast<int>(ErrorCode::AI_DEPENDENCY_FAILED), response.error_code());
        EXPECT_TRUE(storage->getSession(id));
        EXPECT_EQ(static_cast<int>(ErrorCode::AI_SESSION_UNAVAILABLE), History(id).error_code());

        service.reset();
        business.reset();
        release_error = ErrorCode::SUCCESS;
        Start();
        ASSERT_EQ(2U, releases.size());
        EXPECT_EQ(id, releases.back().chat_session_id());
        EXPECT_EQ(file, releases.back().file_id());
        EXPECT_FALSE(releases.back().request_id().empty());
        EXPECT_FALSE(storage->getSession(id));
        EXPECT_TRUE(AIData(database, redis, prefix).ListUnfinished().empty());
    }

    // 真实模型根据上一轮问题回答追问，流式正文与保存的历史一致。
    TEST_F(AIServiceTest, DISABLED_OllamaPlainFollowup)
    {
        ASSERT_NO_FATAL_FAILURE(Start(true));
        const auto id = Create(AI_CHAT_SESSION_TYPE_PLAIN);
        Send(Question(id, "记住订单编号 82531，只回答收到。"));
        const auto answer = Text(Send(Question(id, "上一条消息中的订单编号是多少？只回答编号。")));
        EXPECT_NE(std::string::npos, answer.find("82531"));
        const auto history = History(id);
        ASSERT_EQ(4, history.result().message_list_size());
        EXPECT_EQ(answer, history.result().message_list(3).content());
    }

    // 本地 Ollama 生成查询计划，后端按查询结果组装图表。模型调用邮件工具时仅记入测试列表。
    TEST_F(AIServiceTest, DISABLED_OllamaAnalysisAndMail)
    {
        ASSERT_NO_FATAL_FAILURE(Start(true));
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        const auto frames = Send(Question(id, "按 category 分组计算 qty 总和，别名 total，生成柱状图并回答具体数值。", true));
        ASSERT_EQ(1U, calls.size());
        EXPECT_EQ(0U, calls.front().sql().find("SELECT"));
        EXPECT_NE(std::string::npos, calls.front().sql().find("sum(`qty`)"));
        EXPECT_NE(std::string::npos, calls.front().sql().find("GROUP BY `category`"));
        EXPECT_NE(std::string::npos, Text(frames).find("12"));
        const auto history = History(id);
        ASSERT_EQ(2, history.result().message_list_size());
        EXPECT_EQ(1, history.result().message_list(1).analysis_result().charts_size());
        Send(Question(id, "请将刚才的分析结果发到我的邮箱"));
        ASSERT_EQ(1U, mail.size());
        EXPECT_NE(std::string::npos, mail.front().content().find("12"));
    }

    // 通过真实模型选表和生成更新计划，确认后才向对应工作表提交一次写入。
    TEST_F(AIServiceTest, DISABLED_OllamaExcelWrite)
    {
        ASSERT_NO_FATAL_FAILURE(Start(true));
        const std::string file = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
        OpenFile(file);
        const auto id = Create(AI_CHAT_SESSION_TYPE_EXCEL);
        Bind(id, file);
        const auto preview = Text(Send(Question(id, "把销量工作表中 category 等于配件的记录的 qty 更新为整数 18。")));
        ASSERT_TRUE(calls.empty());
        EXPECT_NE(std::string::npos, preview.find("配件")) << preview;
        const auto command = ConfirmationFromPreview(preview);
        ASSERT_FALSE(command.empty());
        Send(Question(id, command));
        ASSERT_EQ(1U, calls.size());
        EXPECT_EQ(0U, calls.front().sql().find("UPDATE"));
        EXPECT_NE(std::string::npos, calls.front().sql().find("sheet_sales"));
        EXPECT_EQ(id, calls.front().chat_session_id());
        ASSERT_EQ(2, calls.front().params_size());
        EXPECT_EQ(18, calls.front().params(0).int_value());
        EXPECT_EQ("配件", calls.front().params(1).string_value());
    }

    // 逐行计算保留参数顺序，确认前只展示计划。
    TEST_F(AIServiceTest, FormulaUpdateAndConversation)
    {
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        plan = R"({"answer":"可以先预览计算结果。"})";
        EXPECT_EQ("可以先预览计算结果。", Text(Send(Question(id, "应该怎么调整？", true))));
        plan = R"({"operation":"update","values":[{"column":"qty","expression":{"op":"+","args":[{"op":"*","args":[{"column":"qty"},2]},10]}}],"filters":[{"column":"qty","operator":"!=","value":null}]})";
        const auto preview = Text(Send(Question(id, "将非空数量翻倍再加十", true)));
        ASSERT_TRUE(calls.empty());
        EXPECT_NE(std::string::npos, preview.find("((`qty` * 2) + 10)"));
        Send(Question(id, ConfirmationFromPreview(preview), true));
        ASSERT_EQ(1U, calls.size());
        EXPECT_NE(std::string::npos, calls[0].sql().find("SET `qty`=((`qty` * ?) + ?) WHERE `qty` IS NOT NULL"));
        ASSERT_EQ(2, calls[0].params_size());
        EXPECT_EQ(2, calls[0].params(0).int_value());
        EXPECT_EQ(10, calls[0].params(1).int_value());
    }

    TEST(AIExpressionTest, RepeatedColumnsFormCompleteRows)
    {
        DatabaseTableSchema schema;
        schema.add_column_info()->set_name("id");
        schema.add_column_info()->set_name("qty");
        auto plan = Utils::ParseJsonObject(R"({"operation":"insert","values":[{"column":"id","value":6},{"column":"qty","value":4},{"column":"id","value":7},{"column":"qty","value":5}]})");
        const auto result = BuildAIPlan(plan, schema, "sales");
        EXPECT_EQ("INSERT INTO `sales` (`id`, `qty`) VALUES (?, ?), (?, ?)", result.statement.sql());
        ASSERT_EQ(4, result.statement.params_size());
        EXPECT_EQ(7, result.statement.params(2).int_value());
        plan["values"].resize(3);
        EXPECT_THROW(BuildAIPlan(plan, schema, "sales"), Chat2DataException);
        plan["operation"] = "update";
        plan["filters"] = Utils::ParseJsonObject(R"({"a":[{"column":"id","operator":"=","value":1}]})")["a"];
        EXPECT_THROW(BuildAIPlan(plan, schema, "sales"), Chat2DataException);
    }

    TEST(AIExpressionTest, ProjectionAndInvalidOperands)
    {
        DatabaseTableSchema schema;
        schema.add_column_info()->set_name("unit_price");
        auto plan = Utils::ParseJsonObject(R"({"operation":"select","select":[{"expression":{"op":"round","args":[{"column":"unit_price"},2]},"alias":"price"}],"filters":[{"column":"unit_price","operator":"between","value":[10,100]}]})");
        const auto result = BuildAIPlan(plan, schema, "products");
        EXPECT_EQ("SELECT round(`unit_price`, ?) AS `price` FROM `products` WHERE `unit_price` BETWEEN ? AND ?", result.statement.sql());
        EXPECT_EQ(3, result.statement.params_size());
        auto &expr = plan["select"][0]["expression"];
        expr["op"] = "unknown";
        EXPECT_THROW(BuildAIPlan(plan, schema, "products"), Chat2DataException);
        expr["op"] = "+";
        expr["args"][0]["column"] = "hidden";
        EXPECT_THROW(BuildAIPlan(plan, schema, "products"), Chat2DataException);
    }

    // 新增、更新、删除都先返回计划。数据库接收一次已确认的参数化语句。
    TEST_F(AIServiceTest, CheckIntegerReferencesBeforeConfirmation)
    {
        Start();
        use_references = true;
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        plan = R"({"operation":"insert","values":[{"column":"category","value":1},{"column":"qty","value":2},{"column":"category","value":5},{"column":"qty","value":3}]})";
        const auto answer = Text(Send(Question(id, "新增两条记录", true)));
        EXPECT_NE(std::string::npos, answer.find("products.id"));
        EXPECT_EQ(std::string::npos, answer.find("确认执行"));
        EXPECT_EQ(5, planning_input["rowCount"].asInt());
        EXPECT_EQ(3, planning_input["references"][0]["keys"][1].asInt());
        EXPECT_TRUE(calls.empty());
        complete_keys = false;
        EXPECT_NE(std::string::npos, Text(Send(Question(id, "使用指定编号", true))).find("确认执行"));
        EXPECT_TRUE(calls.empty());
    }

    TEST_F(AIServiceTest, ConfirmEachWriteOnce)
    {
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        const std::vector<std::pair<std::string, std::string>> cases = {
            {"INSERT", R"({"operation":"insert","values":[{"column":"category","value":"配件"},{"column":"qty","value":12}]})"},
            {"UPDATE", R"({"operation":"update","values":[{"column":"qty","value":13}],"filters":[{"column":"category","operator":"=","value":"配件"}]})"},
            {"DELETE", R"({"operation":"delete","filters":[{"column":"category","operator":"=","value":"配件"}]})"}
        };
        SendMessageRequest previous_confirmation;
        for (const auto &[sql, input] : cases)
        {
            plan = input;
            const auto before = calls.size();
            const auto preview = Text(Send(Question(id, "修改数据", true)));
            EXPECT_NE(std::string::npos, preview.find("配件")) << preview;
            ASSERT_EQ(before, calls.size());
            const auto command = ConfirmationFromPreview(preview);
            ASSERT_FALSE(command.empty());
            // 重复发送旧确认时，刚生成的计划仍可以执行。
            if (!previous_confirmation.message().empty())
            {
                EXPECT_NE(std::string::npos, Text(Send(previous_confirmation)).find("已失效"));
                ASSERT_EQ(before, calls.size());
            }
            const auto confirmation = Question(id, command, true);
            auto copied_confirmation = confirmation;
            copied_confirmation.set_message("  " + confirmation.message() + "\n");
            EXPECT_NE(std::string::npos, Text(Send(copied_confirmation)).find("影响 1 行"));
            ASSERT_EQ(before + 1, calls.size());
            EXPECT_EQ(0U, calls.back().sql().find(sql));
            EXPECT_EQ("db-connection", calls.back().connection_id());
            EXPECT_EQ(before + 1, calls.size());
            EXPECT_NE(std::string::npos, Text(Send(confirmation)).find("已失效"));
            EXPECT_EQ(before + 1, calls.size());
            previous_confirmation = confirmation;
        }
    }

    // 只有一张工作表时，确认内容用用户能识别的名称，执行仍使用文件对应的实际表。
    TEST_F(AIServiceTest, SingleWorksheetWriteShowsFriendlyTarget)
    {
        single_sheet = true;
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_EXCEL);
        const std::string file = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
        OpenFile(file);
        Bind(id, file);
        plan = R"({"operation":"insert","values":[{"column":"category","value":"配件"},{"column":"qty","value":12}]})";

        const auto preview = Text(Send(Question(id, "在表中新增配件 12 件")));
        EXPECT_NE(std::string::npos, preview.find("当前工作表"));
        EXPECT_EQ(std::string::npos, preview.find("sheet_sales"));
        const auto command = ConfirmationFromPreview(preview);
        ASSERT_FALSE(command.empty());
        Send(Question(id, command));
        ASSERT_EQ(1U, calls.size());
        EXPECT_NE(std::string::npos, calls.front().sql().find("sheet_sales"));
        EXPECT_EQ(id, calls.front().chat_session_id());
    }

    // 确认后未收到数据库回执时提示查看副本，重复确认只会返回原计划已失效。
    TEST_F(AIServiceTest, MissingWriteReplyPointsUserToWorkingCopy)
    {
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        plan = R"({"operation":"insert","values":[{"column":"category","value":"配件"},{"column":"qty","value":12}]})";
        const auto preview = Text(Send(Question(id, "在表中新增配件 12 件", true)));
        const auto command = ConfirmationFromPreview(preview);
        ASSERT_FALSE(command.empty());
        const auto confirmation = Question(id, command, true);

        missing_sql_response = true;
        {
            const auto turn = business->BeginTurn(confirmation);
            try
            {
                business->Send(confirmation, *turn, [](const auto &) {}, [] {});
                ADD_FAILURE() << "缺少数据库回执时应反馈写入结果未知";
            }
            catch (const Chat2DataException &error)
            {
                EXPECT_EQ(ErrorCode::AI_WRITE_RESULT_UNKNOWN, error.Code());
                EXPECT_NE(std::string_view::npos, std::string_view(error.what()).find("查看工作副本"));
            }
        }
        ASSERT_EQ(1U, calls.size());
        EXPECT_EQ(2, History(id).result().message_list_size());
        EXPECT_NE(std::string::npos, Text(Send(confirmation)).find("已失效"));
        EXPECT_EQ(1U, calls.size());
    }

    // 数据库明确返回副本准备失败时，保留原错误，确认消息保持失败状态。
    TEST_F(AIServiceTest, ConfirmedWriteReportsBackupFailure)
    {
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        plan = R"({"operation":"insert","values":[{"column":"category","value":"配件"},{"column":"qty","value":12}]})";
        const auto preview = Text(Send(Question(id, "在表中新增配件 12 件", true)));
        const auto command = ConfirmationFromPreview(preview);
        ASSERT_FALSE(command.empty());

        write_error = ErrorCode::DB_BACKUP_FAILED;
        const auto confirmation = Question(id, command, true);
        const auto turn = business->BeginTurn(confirmation);
        try
        {
            business->Send(confirmation, *turn, [](const auto &) {}, [] {});
            ADD_FAILURE() << "副本准备失败时应返回数据库错误";
        }
        catch (const Chat2DataException &error)
        {
            EXPECT_EQ(ErrorCode::DB_BACKUP_FAILED, error.Code());
        }
        EXPECT_EQ(1U, calls.size());
        EXPECT_EQ(2, History(id).result().message_list_size());
    }

    // 模型重复调用工具时复用投递结果，组合请求发送刚保存的分析。
    TEST_F(AIServiceTest, MailUsesSavedAnalysisAndRegisteredRecipient)
    {
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        // 查询主题中出现「发送」时，模型仍可判定为普通分析。
        Send(Question(id, "统计发送数量", true));
        ASSERT_TRUE(mail.empty());
        const auto first = Send(Question(id, "把最近的分析发到我的邮箱"));
        ASSERT_EQ(1U, mail.size());
        EXPECT_EQ("owner@example.test", mail.front().to_email());
        EXPECT_NE(std::string::npos, mail.front().content().find("12"));
        ASSERT_EQ(4U, first.size());
        ASSERT_TRUE(first[0].has_tool_activity());
        EXPECT_EQ("running", first[0].tool_activity().status());
        ASSERT_TRUE(first[1].has_tool_activity());
        const auto &sent = first[1].tool_activity();
        EXPECT_EQ(first[0].tool_activity().id(), sent.id());
        EXPECT_EQ("succeeded", sent.status());
        EXPECT_EQ("send_latest_analysis_email", sent.tool_name());
        EXPECT_EQ(std::string::npos, sent.result().find("owner@example.test"));
        const auto saved = History(id);
        ASSERT_EQ(4, saved.result().message_list_size());
        const auto &saved_reply = saved.result().message_list(3);
        ASSERT_EQ(1, saved_reply.tool_activities_size());
        EXPECT_EQ(sent.SerializeAsString(), saved_reply.tool_activities(0).SerializeAsString());
        EXPECT_EQ(saved_reply.id(), first.back().completed().assistant_message_id());

        summary = "本轮确认配件共有 18 件。";
        Send(Question(id, "统计销量并发送给我", true));
        ASSERT_EQ(2U, mail.size());
        EXPECT_NE(std::string::npos, mail.back().content().find("18"));
        const auto combined = History(id);
        ASSERT_EQ(6, combined.result().message_list_size());
        const auto &analysis_reply = combined.result().message_list(5);
        EXPECT_TRUE(analysis_reply.has_analysis_result());
        ASSERT_EQ(1, analysis_reply.tool_activities_size());
        EXPECT_EQ("succeeded", analysis_reply.tool_activities(0).status());

        // 第一句话就要求分析并发送时，邮件主题使用本轮保存后生成的会话标题。
        const auto fresh = Create(AI_CHAT_SESSION_TYPE_DB);
        const std::string first_question = "统计销量并发送给我";
        Send(Question(fresh, first_question, true));
        ASSERT_EQ(3U, mail.size());
        EXPECT_EQ(first_question, mail.back().subject());
    }

    // 邮件超时时工具结果保留待确认状态，重开会话仍能看到该提示。
    TEST_F(AIServiceTest, MailToolShowsUnknownDeliveryInHistory)
    {
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        Send(Question(id, "统计销量", true));
        mail_error = ErrorCode::NOTIFY_SEND_TIMEOUT;
        Send(Question(id, "把最近的分析发到我的邮箱"));
        ASSERT_EQ(1U, mail.size());

        const auto history = History(id);
        ASSERT_EQ(4, history.result().message_list_size());
        const auto &reply = history.result().message_list(3);
        ASSERT_EQ(1, reply.tool_activities_size());
        EXPECT_EQ("unknown", reply.tool_activities(0).status());
        EXPECT_NE(std::string::npos, reply.tool_activities(0).result().find("核对邮箱"));
    }

    // 数据库断开后，发往电子信箱的请求仍使用会话里保存的分析。
    TEST_F(AIServiceTest, SendsSavedAnalysisToElectronicMailbox)
    {
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        Send(Question(id, "统计销量", true));

        const auto frames = Send(Question(id, "把刚才的分析发到我的电子信箱"));
        ASSERT_EQ(1U, calls.size());
        ASSERT_EQ(1U, mail.size());
        EXPECT_EQ("owner@example.test", mail.front().to_email());
        EXPECT_NE(std::string::npos, mail.front().content().find("12"));
        EXPECT_NE(std::string::npos, Text(frames).find("分析结果已发送"));
    }

    // 查询整行时，模型可像普通 SQL 一样用星号表示选择所有列。
    TEST_F(AIServiceTest, SelectAllColumnsWithWildcard)
    {
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        plan = R"({"operation":"select","select":[{"column":"*"}]})";
        Send(Question(id, "显示订单的所有字段", true));
        ASSERT_EQ(1U, calls.size());
        EXPECT_EQ("SELECT * FROM `orders`", calls.front().sql());
    }

    // 简短追问由历史提供指代，模型仍用本轮查询行生成小结。
    TEST_F(AIServiceTest, FollowupSummaryUsesConversationContext)
    {
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        Send(Question(id, "统计各品类的销量", true));
        Send(Question(id, "那配件呢？", true));

        ASSERT_EQ(2U, calls.size());
        const auto input = Utils::ParseJsonObject(summary_input);
        EXPECT_EQ("那配件呢？", input["question"].asString());
        EXPECT_EQ("orders", input["table"].asString());
        const auto &history = input["history"];
        ASSERT_EQ(2U, history.size());
        EXPECT_EQ("统计各品类的销量", history[0]["content"].asString());
        EXPECT_EQ("配件共有 12 件。", history[1]["content"].asString());
        EXPECT_EQ("12", input["result"]["rows"][0][1].asString());
    }

    // 同一会话从有图表的分析切换到纯文字分析时，流和历史都带本轮的空图表列表。
    TEST_F(AIServiceTest, AnalysisWithoutChartsEmitsEmptyResult)
    {
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        const auto first = Send(Question(id, "统计销量并绘图", true));
        ASSERT_EQ(3U, first.size());
        EXPECT_EQ(1, first[1].analysis_result().charts_size());

        plan = R"({"operation":"select","select":[{"column":"qty","aggregate":"sum","alias":"total"}]})";
        const auto second = Send(Question(id, "再统计一次，只用文字", true));
        ASSERT_EQ(3U, second.size());
        ASSERT_TRUE(second[1].has_analysis_result());
        EXPECT_EQ(0, second[1].analysis_result().charts_size());
        const auto history = History(id);
        ASSERT_EQ(4, history.result().message_list_size());
        EXPECT_TRUE(history.result().message_list(3).has_analysis_result());
        EXPECT_EQ(0, history.result().message_list(3).analysis_result().charts_size());
    }

    // 当前表结构读取失败时，本轮结束并保留数据库给出的错误原因。
    TEST_F(AIServiceTest, SchemaReadFailureKeepsDatabaseError)
    {
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        schema_error = ErrorCode::DB_QUERY_FAILED;
        const auto request = Question(id, "统计销量", true);
        const auto turn = business->BeginTurn(request);
        try
        {
            business->Send(request, *turn, [](const auto &) {}, [] {});
            ADD_FAILURE() << "读取表结构失败时应返回数据库错误";
        }
        catch (const Chat2DataException &error)
        {
            EXPECT_EQ(ErrorCode::DB_QUERY_FAILED, error.Code());
        }
        EXPECT_TRUE(calls.empty());
        EXPECT_TRUE(History(id).result().message_list().empty());
    }

    // 用户在等待查询时关闭回复，数据库返回后结束本轮，历史仍为空。
    TEST_F(AIServiceTest, ClosedReadSkipsSummary)
    {
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        const auto request = Question(id, "统计销量", true);
        const auto turn = business->BeginTurn(request);
        struct ReplyClosed {};
        const auto check_open = [&]
        {
            if (!calls.empty())
                throw ReplyClosed{};
        };
        EXPECT_THROW(business->Send(request, *turn, [](const auto &) {}, check_open), ReplyClosed);
        EXPECT_EQ(1U, calls.size());
        EXPECT_FALSE(summarized);
        EXPECT_TRUE(History(id).result().message_list().empty());
    }

    // 模型正常结束却没有可见正文时，当前分析失败，历史仍保留上一轮问答。
    TEST_F(AIServiceTest, EmptyModelAnswerKeepsHistory)
    {
        Start();
        const auto id = Create(AI_CHAT_SESSION_TYPE_DB);
        Send(Question(id, "统计销量", true));

        summary = " \n";
        const auto request = Question(id, "再统计一次销量", true);
        const auto turn = business->BeginTurn(request);
        try
        {
            business->Send(request, *turn, [](const auto &) {}, [] {});
            ADD_FAILURE() << "空回复应当返回模型失败";
        }
        catch (const Chat2DataException &error)
        {
            EXPECT_EQ(ErrorCode::AI_MODEL_FAILED, error.Code());
        }
        ASSERT_EQ(2U, calls.size());
        const auto history = History(id);
        ASSERT_EQ(2, history.result().message_list_size());
        EXPECT_EQ("配件共有 12 件。", history.result().message_list(1).content());
    }

    // 重新打开同一份消息库后保留就绪会话，继续清理上次中断的删除。
    TEST_F(AIServiceTest, RestartRetainsReadyHistoryAndFinishesDelete)
    {
        Start();
        const auto kept = Create(AI_CHAT_SESSION_TYPE_PLAIN);
        const auto removed = Create(AI_CHAT_SESSION_TYPE_PLAIN);
        Send(Question(kept, "这条消息留在历史中"));
        Send(Question(removed, "这条会话准备删除"));

        AIData data(database, redis, prefix);
        auto transaction = data.Begin();
        auto row = data.Lock(removed);
        ASSERT_TRUE(row);
        row->status = "deleting";
        data.Update(*row);
        transaction.commit();

        service.reset();
        business.reset();
        storage = std::make_shared<modelBridge::DataManager>((directory / "history.db").string());
        Start();
        EXPECT_EQ(2, History(kept).result().message_list_size());
        EXPECT_FALSE(storage->getSession(removed));
        EXPECT_EQ(static_cast<int>(ErrorCode::AI_SESSION_UNAVAILABLE), History(removed).error_code());
    }
}

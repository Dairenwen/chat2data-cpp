#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>

#include "dbService.pb.h"
#include "errorHandler.hpp"
#include "fileService.pb.h"
#include "userService.pb.h"

#include <etcd/Client.hpp>
#include <gtest/gtest.h>
#include <httplib.h>
#include <json/json.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <future>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

extern char **environ;

namespace
{
    using namespace std::chrono_literals;
    constexpr char kEtcdAddress[] = "http://dev-etcd:2379";

    class Socket
    {
    public:
        Socket() : _fd(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) {}
        ~Socket() { Close(); }
        Socket(const Socket &) = delete;
        Socket &operator=(const Socket &) = delete;

        bool Bind()
        {
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            return _fd >= 0 && bind(_fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0;
        }

        bool Listen() const { return listen(_fd, 1) == 0; }

        int Port() const
        {
            sockaddr_in address{};
            socklen_t length = sizeof(address);
            return getsockname(_fd, reinterpret_cast<sockaddr *>(&address), &length) == 0 ? ntohs(address.sin_port) : -1;
        }

        void Close()
        {
            if (_fd >= 0)
            {
                close(_fd);
                _fd = -1;
            }
        }

    private:
        int _fd;
    };

    class GatewayProcess
    {
    public:
        GatewayProcess()
        {
            char path[] = "/tmp/chat2data-gateway-test-XXXXXX";
            _log_fd = mkstemp(path);
            if (_log_fd >= 0)
            {
                unlink(path);
                fcntl(_log_fd, F_SETFD, FD_CLOEXEC);
            }
        }

        ~GatewayProcess()
        {
            // 超时或断言失败时回收测试启动的进程。
            if (_pid > 0 && !WaitForExit(0ms))
            {
                kill(_pid, SIGKILL);
                while (waitpid(_pid, &_status, 0) < 0 && errno == EINTR)
                {
                }
            }
            if (_log_fd >= 0)
                close(_log_fd);
        }

        bool Start(int port, const std::string &user_service = "userService",
                   const std::string &file_service = "fileService", const std::string &db_service = "dbService")
        {
            if (_log_fd < 0)
                return false;
            std::vector<std::string> args{
                GATEWAY_TEST_EXECUTABLE,
                "--gateway_address=127.0.0.1",
                "--gateway_port=" + std::to_string(port),
                std::string("--etcd_address=") + kEtcdAddress,
                "--user_service=" + user_service,
                "--file_service=" + file_service,
                "--db_service=" + db_service,
                "--log_level=info"};
            std::vector<char *> argv;
            for (auto &arg : args)
                argv.push_back(arg.data());
            argv.push_back(nullptr);

            posix_spawn_file_actions_t actions;
            if (posix_spawn_file_actions_init(&actions) != 0)
                return false;
            int error = posix_spawn_file_actions_adddup2(&actions, _log_fd, STDOUT_FILENO);
            if (error == 0)
                error = posix_spawn_file_actions_adddup2(&actions, _log_fd, STDERR_FILENO);
            pid_t pid = -1;
            if (error == 0)
                error = posix_spawn(&pid, argv[0], &actions, nullptr, argv.data(), environ);
            posix_spawn_file_actions_destroy(&actions);
            if (error == 0)
                _pid = pid;
            return error == 0;
        }

        bool WaitForExit(std::chrono::milliseconds timeout)
        {
            if (_pid <= 0)
                return true;
            const auto deadline = std::chrono::steady_clock::now() + timeout;
            do
            {
                const pid_t result = waitpid(_pid, &_status, WNOHANG);
                if (result == _pid)
                {
                    _pid = -1;
                    return true;
                }
                if (result < 0 && errno != EINTR)
                    return false;
                if (std::chrono::steady_clock::now() >= deadline)
                    return false;
                std::this_thread::sleep_for(20ms);
            } while (true);
        }

        bool Stop(int signal)
        {
            return _pid > 0 && kill(_pid, signal) == 0 && WaitForExit(8s);
        }

        int Status() const { return _status; }

        std::string Logs() const
        {
            std::string logs;
            char buffer[4096];
            off_t offset = 0;
            ssize_t length;
            while ((length = pread(_log_fd, buffer, sizeof(buffer), offset)) > 0)
            {
                logs.append(buffer, static_cast<std::size_t>(length));
                offset += length;
            }
            return logs;
        }

        bool WaitForLog(const std::string &message, std::chrono::seconds timeout)
        {
            const auto deadline = std::chrono::steady_clock::now() + timeout;
            while (std::chrono::steady_clock::now() < deadline)
            {
                if (Logs().find(message) != std::string::npos)
                    return true;
                if (WaitForExit(0ms))
                    return false;
                std::this_thread::sleep_for(50ms);
            }
            return false;
        }

    private:
        pid_t _pid{-1};
        int _status{0};
        int _log_fd{-1};
    };

    bool WaitForHealth(GatewayProcess &process, int port)
    {
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        httplib::Client client("127.0.0.1", port);
        client.set_connection_timeout(0, 100000);
        client.set_read_timeout(1, 0);
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (auto response = client.Get("/health"); response && response->status == 200)
                return true;
            if (process.WaitForExit(0ms))
                return false;
            std::this_thread::sleep_for(50ms);
        }
        return false;
    }

    class GatewayHttpTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            Socket socket;
            ASSERT_TRUE(socket.Bind());
            _port = socket.Port();
            ASSERT_GT(_port, 0);
            // 真实网关进程使用本地临时端口，避免占用固定端口。
            socket.Close();
            ASSERT_TRUE(_gateway.Start(_port));
            ASSERT_TRUE(WaitForHealth(_gateway, _port)) << _gateway.Logs();
        }

        int _port{};
        GatewayProcess _gateway;
    };

    TEST_F(GatewayHttpTest, HealthReportsServiceAndCurrentTime)
    {
        httplib::Client client("127.0.0.1", _port);
        client.set_connection_timeout(1, 0);
        client.set_read_timeout(2, 0);
        const auto before = std::time(nullptr);
        const auto response = client.Get("/health");
        const auto after = std::time(nullptr);
        ASSERT_TRUE(response);
        ASSERT_EQ(response->status, 200);
        EXPECT_EQ(response->get_header_value("Content-Type").find("application/json"), 0u);

        Json::Value body;
        Json::CharReaderBuilder builder;
        std::istringstream stream(response->body);
        std::string errors;
        ASSERT_TRUE(Json::parseFromStream(builder, stream, &body, &errors)) << errors;
        EXPECT_EQ(body["status"].asString(), "healthy");
        EXPECT_EQ(body["service"].asString(), "GatewayService");
        ASSERT_TRUE(body["timestamp"].isInt64());
        EXPECT_GE(body["timestamp"].asInt64(), before - 1);
        EXPECT_LE(body["timestamp"].asInt64(), after + 1);
    }

    TEST_F(GatewayHttpTest, FileMapAndAiRoutesRequireSession)
    {
        // 文件关联和 AI 接口在转发前检查登录凭据，回传本次请求 ID。
        const char *routes[] = {
            "/api/file/chat/map", "/api/ai/models", "/api/ai/session/create", "/api/ai/chatSessionLists",
            "/api/ai/history", "/api/ai/delete", "/api/ai/sendStreamMessage"};
        httplib::Client client("127.0.0.1", _port);
        client.set_connection_timeout(1, 0);
        client.set_read_timeout(2, 0);
        for (const auto *path : routes)
        {
            SCOPED_TRACE(path);
            const auto response = client.Post(path, R"({"requestId":"missing-session"})", "application/json");
            ASSERT_TRUE(response);
            EXPECT_EQ(response->status, 400);
            EXPECT_EQ(response->get_header_value("Content-Type"), "application/json; charset=utf-8");
            Json::Value body;
            Json::CharReaderBuilder reader;
            std::istringstream input(response->body);
            ASSERT_TRUE(Json::parseFromStream(reader, input, &body, nullptr));
            EXPECT_EQ(body["requestId"].asString(), "missing-session");
            EXPECT_EQ(body["errorCode"].asInt(), std::string(path) == "/api/file/chat/map" ? 200 : 600);
            EXPECT_FALSE(body["errorMsg"].asString().empty());
            EXPECT_FALSE(body.isMember("result"));
        }
    }

    TEST_F(GatewayHttpTest, UnknownRouteAndWrongMethodReturnNotFound)
    {
        httplib::Client client("127.0.0.1", _port);
        client.set_connection_timeout(1, 0);
        client.set_read_timeout(2, 0);
        const auto missing = client.Get("/api/unknown");
        const auto wrong_method = client.Get("/api/user/register");
        ASSERT_TRUE(missing);
        ASSERT_TRUE(wrong_method);
        EXPECT_EQ(missing->status, 404);
        EXPECT_EQ(wrong_method->status, 404);
    }

    TEST_F(GatewayHttpTest, HandlesConcurrentHealthRequests)
    {
        // 每个线程使用独立客户端，模拟多个用户同时请求。
        std::mutex failures_mutex;
        std::vector<std::string> failures;
        std::vector<std::thread> threads;
        for (int i = 0; i < 8; ++i)
        {
            threads.emplace_back([this, &failures, &failures_mutex]
                                 {
            httplib::Client client("127.0.0.1", _port);
            client.set_connection_timeout(5, 0);
            client.set_read_timeout(5, 0);
            for (int j = 0; j < 10; ++j)
            {
                const auto response = client.Get("/health");
                if (!response || response->status != 200 || response->body.find("healthy") == std::string::npos)
                {
                    std::lock_guard<std::mutex> lock(failures_mutex);
                    failures.push_back(response ? "健康响应内容或状态错误" : httplib::to_string(response.error()));
                }
            } });
        }
        for (auto &thread : threads)
            thread.join();
        for (const auto &failure : failures)
            ADD_FAILURE() << failure;
    }

    class GatewaySignalTest : public GatewayHttpTest, public ::testing::WithParamInterface<int>
    {
    };

    TEST_P(GatewaySignalTest, StopsCleanlyOnSignal)
    {
        // 等到服务发现管理线程启动，再验证信号退出。
        ASSERT_TRUE(_gateway.WaitForLog("启动服务发现", 10s)) << _gateway.Logs();
        ASSERT_TRUE(_gateway.Stop(GetParam())) << _gateway.Logs();
        ASSERT_TRUE(WIFEXITED(_gateway.Status())) << _gateway.Logs();
        EXPECT_EQ(WEXITSTATUS(_gateway.Status()), 0);
        EXPECT_NE(_gateway.Logs().find("网关服务发现已停止"), std::string::npos);
    }

    INSTANTIATE_TEST_SUITE_P(ExitSignals, GatewaySignalTest, ::testing::Values(SIGINT, SIGTERM));

    TEST(GatewayStartupTest, OccupiedPortIsReportedAsFailure)
    {
        // 保持本地监听套接字打开，模拟端口被其他服务占用。
        Socket occupied;
        ASSERT_TRUE(occupied.Bind());
        ASSERT_TRUE(occupied.Listen());
        const int port = occupied.Port();
        ASSERT_GT(port, 0);

        GatewayProcess gateway;
        ASSERT_TRUE(gateway.Start(port));
        ASSERT_TRUE(gateway.WaitForExit(10s)) << gateway.Logs();
        ASSERT_TRUE(WIFEXITED(gateway.Status())) << gateway.Logs();
        EXPECT_NE(WEXITSTATUS(gateway.Status()), 0);
        EXPECT_NE(gateway.Logs().find("网关监听地址绑定失败"), std::string::npos);
    }

    TEST(GatewayStartupTest, InvalidPortIsRejected)
    {
        GatewayProcess gateway;
        ASSERT_TRUE(gateway.Start(0));
        ASSERT_TRUE(gateway.WaitForExit(5s)) << gateway.Logs();
        ASSERT_TRUE(WIFEXITED(gateway.Status())) << gateway.Logs();
        EXPECT_NE(WEXITSTATUS(gateway.Status()), 0);
        EXPECT_NE(gateway.Logs().find("无效的网关端口"), std::string::npos);
    }

    class EtcdTestKey
    {
    public:
        EtcdTestKey(etcd::Client &client, std::string key, std::string value)
            : _client(client), _key(std::move(key)), _value(std::move(value)) {}
        ~EtcdTestKey()
        {
            if (_created)
            {
                try
                {
                    if (!_client.rm_if(_key, _value).get().is_ok())
                        ADD_FAILURE() << "清理测试键失败: " << _key;
                }
                catch (const std::exception &error)
                {
                    ADD_FAILURE() << "清理测试键失败: " << error.what();
                }
            }
        }

        bool Create(std::int64_t lease)
        {
            _created = _client.add(_key, _value, lease).get().is_ok();
            return _created;
        }

        bool Remove()
        {
            const bool removed = _client.rm_if(_key, _value).get().is_ok();
            if (removed)
                _created = false;
            return removed;
        }

    private:
        etcd::Client &_client;
        std::string _key;
        std::string _value;
        bool _created{false};
    };

    using chat2data::ErrorCode;
    constexpr char kTestSession[] = "file-test-session";
    constexpr char kTestUser[] = "file-test-user";
    constexpr char kWorkbookId[] = "0123456789abcdef0123456789abcdef";
    constexpr char kSQLiteId[] = "fedcba9876543210fedcba9876543210";
    const std::string kWorkbookBytes("workbook\0data", 13);

    // 固定登录会话，供下游 RPC 核对网关转发的用户身份。
    class TestUserService final : public chat2Data::UserService
    {
    public:
        bool LoggedOut() const { return _logged_out.load(); }

    private:
        void IsSessionValid(google::protobuf::RpcController *, const chat2Data::IsSessionValidRequest *request,
                            chat2Data::IsSessionValidResponse *response, google::protobuf::Closure *done) override
        {
            brpc::ClosureGuard guard(done);
            response->set_request_id(request->request_id());
            if (request->session_id() == kTestSession && !LoggedOut())
            {
                response->set_valid(true);
                response->set_user_id(kTestUser);
            }
        }
        void Logout(google::protobuf::RpcController *, const chat2Data::LogoutRequest *request,
                    chat2Data::LogoutResponse *response, google::protobuf::Closure *done) override
        {
            brpc::ClosureGuard guard(done);
            EXPECT_EQ(request->session_id(), kTestSession);
            _logged_out.store(true);
            response->set_request_id(request->request_id());
        }

        std::atomic<bool> _logged_out{false};
    };

    class FileTestService final : public chat2Data::FileService
    {
        template <typename Request, typename Response>
        static void CheckIdentity(const Request &request, Response &response)
        {
            EXPECT_EQ(request.session_id(), kTestSession);
            EXPECT_EQ(request.user_id(), kTestUser);
            response.set_request_id(request.request_id());
        }

        void UploadFile(google::protobuf::RpcController *controller, const chat2Data::UploadFileRequest *request,
                        chat2Data::UploadFileResponse *response, google::protobuf::Closure *done) override
        {
            brpc::ClosureGuard guard(done);
            CheckIdentity(*request, *response);
            EXPECT_EQ(request->file_id(), kWorkbookId);
            EXPECT_EQ(static_cast<brpc::Controller *>(controller)->request_attachment().to_string(), kWorkbookBytes);
            response->mutable_result()->set_file_id(request->file_id());
        }

        void PreviewExcel(google::protobuf::RpcController *, const chat2Data::PreviewExcelRequest *request,
                          chat2Data::PreviewExcelResponse *response, google::protobuf::Closure *done) override
        {
            brpc::ClosureGuard guard(done);
            CheckIdentity(*request, *response);
            EXPECT_EQ(request->file_id(), kWorkbookId);
            const bool first_page = request->request_id() == "preview-first";
            EXPECT_EQ(request->sheet_name(), first_page ? "" : "销售");
            EXPECT_EQ(request->page_number(), first_page ? 0 : 2);
            EXPECT_EQ(request->page_size(), first_page ? 0 : 1);

            auto *result = response->mutable_result();
            result->set_file_id(request->file_id());
            result->set_file_name("报表.xlsx");
            result->set_file_size(kWorkbookBytes.size());
            result->set_file_ext("xlsx");
            auto *sheet = result->mutable_excel_data()->add_sheets();
            sheet->set_name("销售");
            sheet->set_total_rows(2);
            sheet->set_col_count(2);
            sheet->set_current_page(first_page ? 1 : 2);
            sheet->set_total_pages(first_page ? 1 : 2);
            sheet->set_page_size(first_page ? 50 : 1);
            sheet->add_columns("商品");
            sheet->add_columns("备注");
            if (first_page)
            {
                auto *row = sheet->add_data();
                row->add_cells("键盘");
                row->add_cells("现货");
            }
            auto *row = sheet->add_data();
            row->add_cells("鼠标");
            row->add_cells("");
        }

        void DeleteFile(google::protobuf::RpcController *, const chat2Data::DeleteFileRequest *request,
                        chat2Data::DeleteFileResponse *response, google::protobuf::Closure *done) override
        {
            brpc::ClosureGuard guard(done);
            CheckIdentity(*request, *response);
            EXPECT_EQ(request->file_id(), kSQLiteId);
            if (request->request_id() == "delete-in-use")
            {
                response->set_error_code(static_cast<int>(ErrorCode::FILE_SQLITE_IN_USE));
                response->set_error_msg("请先断开 SQLite 连接再删除文件");
            }
        }
    };

    void ExpectJsonReply(const httplib::Result &response, const char *request_id, ErrorCode code, int status,
                         Json::Value &body)
    {
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, status);
        EXPECT_EQ(response->get_header_value("Content-Type"), "application/json; charset=utf-8");
        Json::CharReaderBuilder reader;
        std::istringstream input(response->body);
        ASSERT_TRUE(Json::parseFromStream(reader, input, &body, nullptr)) << response->body;
        EXPECT_EQ(body["requestId"].asString(), request_id);
        EXPECT_EQ(body["errorCode"].asInt(), static_cast<int>(code));
    }

    TEST(GatewayFileTest, RelaysBinaryUploadPreviewAndDelete)
    {
        // 为真实网关进程发布独立的用户和文件 RPC 节点。
        TestUserService user;
        FileTestService files;
        brpc::Server rpc;
        ASSERT_EQ(rpc.AddService(&user, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(rpc.AddService(&files, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(rpc.Start("127.0.0.1:0", nullptr), 0);
        const auto endpoint = "127.0.0.1:" + std::to_string(rpc.listen_address().port);
        const auto suffix = std::to_string(getpid());
        const auto user_name = "gateway-file-user-" + suffix;
        const auto file_name = "gateway-file-rpc-" + suffix;
        etcd::Client etcd(kEtcdAddress);
        etcd.set_grpc_timeout(2s);
        const auto lease = etcd.leasegrant(120).get();
        ASSERT_TRUE(lease.is_ok());
        EtcdTestKey user_key(etcd, "/" + user_name + "/node", endpoint);
        EtcdTestKey file_key(etcd, "/" + file_name + "/node", endpoint);
        ASSERT_TRUE(user_key.Create(lease.value().lease()));
        ASSERT_TRUE(file_key.Create(lease.value().lease()));

        Socket socket;
        ASSERT_TRUE(socket.Bind());
        const int port = socket.Port();
        ASSERT_GT(port, 0);
        socket.Close();
        GatewayProcess gateway;
        ASSERT_TRUE(gateway.Start(port, user_name, file_name));
        ASSERT_TRUE(WaitForHealth(gateway, port)) << gateway.Logs();
        ASSERT_TRUE(gateway.WaitForLog("服务上线 " + user_name + " " + endpoint, 12s)) << gateway.Logs();
        ASSERT_TRUE(gateway.WaitForLog("服务上线 " + file_name + " " + endpoint, 12s)) << gateway.Logs();

        // 上传保留二进制附件，预览覆盖默认页和指定工作表的下一页。
        httplib::Client client("127.0.0.1", port);
        client.set_connection_timeout(1, 0);
        client.set_read_timeout(5, 0);
        const std::string session_query = std::string("&sessionId=") + kTestSession;
        const auto upload_path = "/api/file/upload?requestId=upload" + session_query + "&fileId=" + kWorkbookId;
        Json::Value body;
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(client.Post(upload_path, kWorkbookBytes, "application/octet-stream"),
                                               "upload", ErrorCode::SUCCESS, 200, body));
        EXPECT_EQ(body["result"]["fileId"].asString(), kWorkbookId);

        Json::Value preview(Json::objectValue);
        preview["requestId"] = "preview-first";
        preview["sessionId"] = kTestSession;
        preview["fileId"] = kWorkbookId;
        auto post_preview = [&]
        {
            return client.Post("/api/file/preview", Json::writeString(Json::StreamWriterBuilder{}, preview),
                               "application/json");
        };
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(post_preview(), "preview-first", ErrorCode::SUCCESS, 200, body));
        EXPECT_EQ(body["result"]["excelData"]["sheets"][0]["currentPage"].asInt(), 1);
        EXPECT_EQ(body["result"]["excelData"]["sheets"][0]["data"][0][0].asString(), "键盘");

        preview["requestId"] = "preview-next";
        preview["sheetName"] = "销售";
        preview["page"] = 2;
        preview["pageSize"] = 1;
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(post_preview(), "preview-next", ErrorCode::SUCCESS, 200, body));
        const auto &result = body["result"];
        EXPECT_EQ(result["fileName"].asString(), "报表.xlsx");
        EXPECT_EQ(result["fileExt"].asString(), "xlsx");
        EXPECT_EQ(result["fileSize"].asUInt64(), kWorkbookBytes.size());
        const auto &sheet = result["excelData"]["sheets"][0];
        EXPECT_EQ(sheet["name"].asString(), "销售");
        EXPECT_EQ(sheet["totalRows"].asInt(), 2);
        EXPECT_EQ(sheet["colCount"].asInt(), 2);
        EXPECT_EQ(sheet["currentPage"].asInt(), 2);
        EXPECT_EQ(sheet["totalPages"].asInt(), 2);
        EXPECT_EQ(sheet["pageSize"].asInt(), 1);
        EXPECT_EQ(sheet["columns"][0].asString(), "商品");
        ASSERT_EQ(sheet["data"].size(), 1U);
        EXPECT_EQ(sheet["data"][0][0].asString(), "鼠标");
        EXPECT_EQ(sheet["data"][0][1].asString(), "");

        preview["requestId"] = "expired";
        preview["sessionId"] = "expired-session";
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(post_preview(), "expired", ErrorCode::USER_SESSION_NOT_FOUND, 401, body));

        // 占用时透传文件服务的提示，解除占用后删除只返回公共字段。
        const auto delete_path = std::string("/api/file/") + kSQLiteId + "?requestId=";
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(client.Delete(delete_path + "delete-in-use" + session_query),
                                               "delete-in-use", ErrorCode::FILE_SQLITE_IN_USE, 200, body));
        EXPECT_EQ(body["errorMsg"].asString(), "请先断开 SQLite 连接再删除文件");
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(client.Delete(delete_path + "delete" + session_query),
                                               "delete", ErrorCode::SUCCESS, 200, body));
        EXPECT_FALSE(body.isMember("result"));
    }

    constexpr char kDbConnection[] = "test-db-connection";

    // 按数据库接口返回固定数据，核对网关写入的身份和业务字段。
    class DatabaseTestService final : public chat2Data::DatabaseService
    {
    public:
        explicit DatabaseTestService(const TestUserService &user) : _user(user) {}
        bool WaitForConnect() { return _connect_started.get_future().wait_for(5s) == std::future_status::ready; }
        bool ClosedRacingConnection() const { return _closed_racing_connection.load(); }

    private:
        template <typename Request, typename Response>
        static void SetReply(const Request &request, Response &response)
        {
            EXPECT_EQ(request.user_id(), kTestUser);
            EXPECT_EQ(request.session_id(), kTestSession);
            response.set_request_id(request.request_id());
        }

        void ConnectDatabase(google::protobuf::RpcController *, const chat2Data::ConnectDatabaseRequest *request,
                             chat2Data::ConnectDatabaseResponse *response, google::protobuf::Closure *done) override
        {
            brpc::ClosureGuard guard(done);
            SetReply(*request, *response);
            const auto &database = request->database();
            if (request->request_id() == "connect-mysql")
            {
                EXPECT_EQ(database.type(), chat2Data::DATABASE_TYPE_MYSQL);
                EXPECT_TRUE(database.has_mysql_config());
                const auto &mysql = database.mysql_config();
                EXPECT_EQ(mysql.host(), "dev-mysql");
                EXPECT_EQ(mysql.port(), 3306U);
                EXPECT_EQ(mysql.name(), "reporting");
                EXPECT_EQ(mysql.username(), "report-reader");
                EXPECT_TRUE(mysql.password().empty());
                EXPECT_EQ(mysql.charset(), "utf8mb4");
            }
            else
            {
                EXPECT_EQ(database.type(), chat2Data::DATABASE_TYPE_SQLITE);
                EXPECT_TRUE(database.has_sqlite_config());
                EXPECT_EQ(database.sqlite_config().file_id(), kSQLiteId);
                EXPECT_FALSE(database.sqlite_config().readonly());
            }
            if (request->request_id() == "connect-racing-logout")
            {
                _connect_started.set_value();
                // 模拟建连请求已鉴权，但在退出清理完成后才返回连接 ID。
                EXPECT_EQ(_logout_cleaned.get_future().wait_for(5s), std::future_status::ready);
            }
            response->mutable_result()->set_connection_id(kDbConnection);
        }

        void ListTables(google::protobuf::RpcController *, const chat2Data::ListTablesRequest *request,
                        chat2Data::ListTablesResponse *response, google::protobuf::Closure *done) override
        {
            brpc::ClosureGuard guard(done);
            SetReply(*request, *response);
            EXPECT_EQ(request->connection_id(), kDbConnection);
            if (request->request_id() == "tables-closed")
            {
                response->set_error_code(static_cast<int>(ErrorCode::DB_CONNECTION_UNAVAILABLE));
                response->set_error_msg("连接已断开");
                return;
            }
            auto *result = response->mutable_result();
            if (request->request_id() == "tables")
                result->add_table_list("sales");
        }

        void GetTableData(google::protobuf::RpcController *, const chat2Data::GetTableDataRequest *request,
                          chat2Data::GetTableDataResponse *response, google::protobuf::Closure *done) override
        {
            brpc::ClosureGuard guard(done);
            SetReply(*request, *response);
            EXPECT_EQ(request->connection_id(), kDbConnection);
            EXPECT_EQ(request->table_name(), "sales");
            EXPECT_EQ(request->force_original(), request->request_id() == "original");
            auto *result = response->mutable_result();
            auto *column = result->mutable_table_schema()->add_column_info();
            column->set_name("product");
            column->set_type("TEXT");
            EXPECT_EQ(request->page_number(), request->force_original() ? 0u : 2u);
            EXPECT_EQ(request->page_size(), request->force_original() ? 0u : 50u);
            auto *data = result->mutable_table_data();
            data->set_total_rows(request->force_original() ? 1 : 100);
            data->set_total_pages(request->force_original() ? 1 : 2);
            data->set_current_page(request->force_original() ? 1 : 2);
            data->set_page_size(50);
            data->add_rows()->add_cells(request->force_original() ? "键盘" : "鼠标");
        }

        void GetConnTempTables(google::protobuf::RpcController *, const chat2Data::GetConnTempTablesRequest *request,
                               chat2Data::GetConnTempTablesResponse *response, google::protobuf::Closure *done) override
        {
            brpc::ClosureGuard guard(done);
            SetReply(*request, *response);
            EXPECT_EQ(request->connection_id(), kDbConnection);
            auto *result = response->mutable_result();
            if (request->request_id() == "status-modified")
            {
                result->add_temp_tables("sales");
                result->set_has_modifications(true);
            }
        }

        void DisconnectDatabase(google::protobuf::RpcController *, const chat2Data::DisconnectDatabaseRequest *request,
                                chat2Data::DisconnectDatabaseResponse *response, google::protobuf::Closure *done) override
        {
            brpc::ClosureGuard guard(done);
            SetReply(*request, *response);
            EXPECT_EQ(request->connection_id(), kDbConnection);
            if (request->request_id() == "connect-racing-logout")
                _closed_racing_connection.store(true);
        }

        void DeleteUserAllConn(google::protobuf::RpcController *, const chat2Data::DeleteUserAllConnRequest *request,
                               chat2Data::DeleteUserAllConnResponse *response, google::protobuf::Closure *done) override
        {
            brpc::ClosureGuard guard(done);
            SetReply(*request, *response);
            EXPECT_EQ(request->request_id(), "logout");
            EXPECT_TRUE(_user.LoggedOut());
            _logout_cleaned.set_value();
        }

        const TestUserService &_user;
        std::promise<void> _connect_started, _logout_cleaned;
        std::atomic<bool> _closed_racing_connection{false};
    };

    TEST(GatewayDatabaseTest, RelaysConnectionTableAndStatusRequests)
    {
        TestUserService user;
        DatabaseTestService database(user);
        brpc::Server rpc;
        ASSERT_EQ(rpc.AddService(&user, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(rpc.AddService(&database, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(rpc.Start("127.0.0.1:0", nullptr), 0);
        const auto endpoint = "127.0.0.1:" + std::to_string(rpc.listen_address().port);
        const auto suffix = std::to_string(getpid());
        const auto user_name = "gateway-db-user-" + suffix;
        const auto db_name = "gateway-db-rpc-" + suffix;
        etcd::Client etcd(kEtcdAddress);
        etcd.set_grpc_timeout(2s);
        const auto lease = etcd.leasegrant(120).get();
        ASSERT_TRUE(lease.is_ok());
        EtcdTestKey user_key(etcd, "/" + user_name + "/node", endpoint);
        EtcdTestKey db_key(etcd, "/" + db_name + "/node", endpoint);
        ASSERT_TRUE(user_key.Create(lease.value().lease()));

        Socket socket;
        ASSERT_TRUE(socket.Bind());
        const int port = socket.Port();
        ASSERT_GT(port, 0);
        socket.Close();
        GatewayProcess gateway;
        ASSERT_TRUE(gateway.Start(port, user_name, "fileService", db_name));
        ASSERT_TRUE(WaitForHealth(gateway, port)) << gateway.Logs();
        ASSERT_TRUE(gateway.WaitForLog("服务上线 " + user_name + " " + endpoint, 12s)) << gateway.Logs();

        httplib::Client client("127.0.0.1", port);
        client.set_connection_timeout(1, 0);
        client.set_read_timeout(5, 0);
        Json::Value body;
        auto post = [&](const char *route, const char *id, Json::Value fields, const char *session = kTestSession)
        {
            fields["requestId"] = id;
            fields["sessionId"] = session;
            return client.Post(route, Json::writeString(Json::StreamWriterBuilder{}, fields), "application/json");
        };
        const auto tables_query = std::string("&sessionId=") + kTestSession + "&connectionId=" + kDbConnection;
        auto tables = [&](const char *id)
        {
            return client.Get("/api/db/tables?requestId=" + std::string(id) + tables_query);
        };

        // 用户鉴权通过后，网关在发现数据库节点前报告服务不可用。
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(tables("offline"), "offline", ErrorCode::GATEWAY_DB_RPC_FAILED, 503, body));
        ASSERT_TRUE(db_key.Create(lease.value().lease()));
        ASSERT_TRUE(gateway.WaitForLog("服务上线 " + db_name + " " + endpoint, 12s)) << gateway.Logs();

        Json::Value fields;
        auto &connection = fields["database"];
        connection["type"] = "MySQL";
        auto &mysql = connection["MySQL"];
        mysql["host"] = "dev-mysql";
        mysql["port"] = 3306;
        mysql["name"] = "reporting";
        mysql["username"] = "report-reader";
        mysql["password"] = "";
        mysql["charset"] = "utf8mb4";
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(post("/api/db/connect", "connect-mysql", fields), "connect-mysql",
                                                ErrorCode::SUCCESS, 200, body));
        EXPECT_EQ(body["result"]["connectionId"].asString(), kDbConnection);
        connection = Json::Value(Json::objectValue);
        connection["type"] = "SQLite";
        connection["SQLite"]["fileId"] = kSQLiteId;
        connection["SQLite"]["readonly"] = false;
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(post("/api/db/connect", "connect-sqlite", fields), "connect-sqlite",
                                                ErrorCode::SUCCESS, 200, body));
        EXPECT_EQ(body["result"]["connectionId"].asString(), kDbConnection);

        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(tables("tables"), "tables", ErrorCode::SUCCESS, 200, body));
        EXPECT_EQ(body["result"]["tableList"][0].asString(), "sales");
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(tables("empty-tables"), "empty-tables", ErrorCode::SUCCESS, 200, body));
        EXPECT_EQ(body["result"]["tableList"], Json::Value(Json::arrayValue));

        // 切换原表与备份时沿用同一个连接，状态字段始终位于响应顶层。
        Json::Value query;
        query["connectionId"] = kDbConnection;
        query["tableName"] = "sales";
        query["forceOriginal"] = true;
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(post("/api/db/table/data", "original", query), "original",
                                                ErrorCode::SUCCESS, 200, body));
        EXPECT_EQ(body["result"]["tableData"]["rows"][0]["cells"][0].asString(), "键盘");
        query["forceOriginal"] = false;
        query["pageNumber"] = 2;
        query["pageSize"] = 50;
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(post("/api/db/table/data", "backup", query), "backup",
                                                ErrorCode::SUCCESS, 200, body));
        EXPECT_EQ(body["result"]["tableSchema"]["columnInfo"][0]["name"].asString(), "product");
        EXPECT_EQ(body["result"]["tableSchema"]["columnInfo"][0]["type"].asString(), "TEXT");
        EXPECT_EQ(body["result"]["tableData"]["rows"][0]["cells"][0].asString(), "鼠标");
        EXPECT_EQ(body["result"]["tableData"]["totalRows"].asUInt64(), 100u);
        EXPECT_EQ(body["result"]["tableData"]["currentPage"].asUInt(), 2u);
        EXPECT_EQ(body["result"]["tableData"]["totalPages"].asUInt64(), 2u);
        EXPECT_EQ(body["result"]["tableData"]["pageSize"].asUInt(), 50u);
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(post("/api/db/table/data", "expired", query, "expired-session"),
                                                "expired", ErrorCode::USER_SESSION_NOT_FOUND, 401, body));

        Json::Value identity;
        identity["connectionId"] = kDbConnection;
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(post("/api/db/connection/status", "status-empty", identity),
                                                "status-empty", ErrorCode::SUCCESS, 200, body));
        EXPECT_EQ(body["tempTables"], Json::Value(Json::arrayValue));
        EXPECT_EQ(body["hasModifications"], Json::Value(false));
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(post("/api/db/connection/status", "status-modified", identity),
                                                "status-modified", ErrorCode::SUCCESS, 200, body));
        EXPECT_EQ(body["tempTables"][0].asString(), "sales");
        EXPECT_EQ(body["hasModifications"], Json::Value(true));
        EXPECT_FALSE(body.isMember("result"));

        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(post("/api/db/disconnect", "disconnect", identity), "disconnect",
                                                ErrorCode::SUCCESS, 200, body));
        EXPECT_FALSE(body.isMember("result"));
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(tables("tables-closed"), "tables-closed",
                                                ErrorCode::DB_CONNECTION_UNAVAILABLE, 200, body));
        EXPECT_EQ(body["errorMsg"].asString(), "连接已断开");

        // 建连与退出交叠时，退出回收必须先撤销会话，随后完成的建连也应释放。
        fields["requestId"] = "connect-racing-logout";
        fields["sessionId"] = kTestSession;
        auto opening = std::async(std::launch::async, [&]
                                  {
            httplib::Client concurrent("127.0.0.1", port);
            concurrent.set_read_timeout(12, 0);
            return concurrent.Post("/api/db/connect", Json::writeString(Json::StreamWriterBuilder{}, fields), "application/json"); });
        ASSERT_TRUE(database.WaitForConnect());
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(post("/api/user/logout", "logout", {}), "logout", ErrorCode::SUCCESS, 200, body));
        ASSERT_NO_FATAL_FAILURE(ExpectJsonReply(opening.get(), "connect-racing-logout",
                                                ErrorCode::USER_SESSION_NOT_FOUND, 401, body));
        EXPECT_TRUE(database.ClosedRacingConnection());
    }

    TEST(GatewayDiscoveryTest, DiscoversExistingAndNewNodesAndTheirRemoval)
    {
        etcd::Client etcd(kEtcdAddress);
        etcd.set_grpc_timeout(2s);
        ASSERT_TRUE(etcd.head().get().is_ok()) << "无法连接测试用 etcd";
        const auto id = std::to_string(getpid()) + "-" +
                        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const std::string service = "gatewayTest-" + id;
        const std::string endpoint = "127.0.0.1:19001";
        EtcdTestKey key(etcd, "/" + service + "/node", endpoint);
        // 使用独立租约，测试进程异常退出时测试键也会自动过期。
        const auto lease = etcd.leasegrant(120).get();
        ASSERT_TRUE(lease.is_ok());
        ASSERT_TRUE(key.Create(lease.value().lease()));

        Socket socket;
        ASSERT_TRUE(socket.Bind());
        const int port = socket.Port();
        ASSERT_GT(port, 0);
        socket.Close();
        GatewayProcess gateway;
        ASSERT_TRUE(gateway.Start(port, service));
        ASSERT_TRUE(WaitForHealth(gateway, port)) << gateway.Logs();
        ASSERT_TRUE(gateway.WaitForLog("服务上线 " + service + " " + endpoint, 12s)) << gateway.Logs();
        ASSERT_TRUE(key.Remove());
        ASSERT_TRUE(gateway.WaitForLog("服务下线 " + service + " " + endpoint, 12s)) << gateway.Logs();

        // 服务发现运行后再注册节点，覆盖运行期间的上线和下线。
        const std::string new_endpoint = "127.0.0.1:19002";
        EtcdTestKey new_key(etcd, "/" + service + "/new-node", new_endpoint);
        ASSERT_TRUE(new_key.Create(lease.value().lease()));
        ASSERT_TRUE(gateway.WaitForLog("服务上线 " + service + " " + new_endpoint, 12s)) << gateway.Logs();
        ASSERT_TRUE(new_key.Remove());
        ASSERT_TRUE(gateway.WaitForLog("服务下线 " + service + " " + new_endpoint, 12s)) << gateway.Logs();
        ASSERT_TRUE(gateway.Stop(SIGTERM)) << gateway.Logs();
        ASSERT_TRUE(WIFEXITED(gateway.Status()));
        EXPECT_EQ(WEXITSTATUS(gateway.Status()), 0);
    }
}

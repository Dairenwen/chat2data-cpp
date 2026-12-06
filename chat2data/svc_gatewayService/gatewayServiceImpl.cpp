#include "gatewayServiceImpl.hpp"
#include "errorHandler.hpp"
#include "fileService.pb.h"
#include "userService.pb.h"
#include "utils.hpp"

#include <BreezeLog.hpp>
#include <BreezeRPC.hpp>
#include <BreezeUtil.hpp>
#include <gflags/gflags.h>
#include <httplib.h>

#include <chrono>
#include <string>
#include <string_view>
#include <utility>

DECLARE_string(user_service);
DECLARE_string(file_service);
DECLARE_int32(get_code_rpc_timeout_ms);

namespace chat2data
{
    namespace
    {
        using chat2data::ErrorCode;
        using chat2Data::FileService_Stub;
        using chat2Data::UserService_Stub;
        using chat2data::Utils;

        // 将 RPC 调用结果封装为 HTTP 响应，若 result 为空则不返回 result 字段
        void Reply(httplib::Response &response, int status, const std::string &request_id, int code, const std::string &message, const Json::Value &result = {})
        {
            Json::Value body(Json::objectValue);
            body["requestId"] = request_id;
            body["errorCode"] = code;
            body["errorMsg"] = message;
            if (!result.isNull())
                body["result"] = result;

            const auto json = BreezeUtil::JSON::serialize(body);
            response.status = json ? status : 500;
            if (json)
                response.set_content(*json, "application/json; charset=utf-8");
        }

        // 将错误码和错误信息封装为 HTTP 响应
        void ReplyError(httplib::Response &response, int status, const std::string &request_id, ErrorCode code)
        {
            Reply(response, status, request_id, static_cast<int>(code), chat2data::error2String(code));
        }

        // 优先使用查询参数中的请求 ID，JSON 请求也可从请求体取值。
        void ReplyNotImplemented(const httplib::Request &request, httplib::Response &response)
        {
            auto request_id = request.get_param_value("requestId");
            if (request_id.empty() && request.get_header_value("Content-Type").find("application/json") == 0)
                request_id = Utils::ReadJsonString(Utils::ParseJsonObject(request.body), "requestId");
            ReplyError(response, 501, request_id, ErrorCode::GATEWAY_NOT_IMPLEMENTED);
        }

        // 使用模版函数定义用户服务的 RPC 方法类型，便于后续调用
        template <typename Request, typename Response>
        using UserMethod = void (UserService_Stub::*)(google::protobuf::RpcController *, const Request *, Response *, google::protobuf::Closure *);

        // 每次 RPC 只发一次，避免重复注册、创建会话或发送验证码。
        template <typename Request, typename Response>
        bool CallUser(UserService_Stub &stub, UserMethod<Request, Response> method, const Request &request, Response &result, httplib::Response &http_response, int timeout_ms = -1)
        {
            brpc::Controller controller;
            if (timeout_ms > 0) // 设置的超时是为通知服务的 RPC 调用提供的预算
                controller.set_timeout_ms(timeout_ms);
            controller.set_max_retry(0);                             // 默认不重试，避免重复注册、创建会话或发送验证码
            (stub.*method)(&controller, &request, &result, nullptr); // 调用 RPC 方法
            if (!controller.Failed() && result.request_id() == request.request_id())
                return true;

            WRN("调用用户 RPC 失败，请求类型 {}", request.GetDescriptor()->name());
            ReplyError(http_response, 502, request.request_id(), ErrorCode::GATEWAY_USER_RPC_FAILED);
            return false;
        }

        // 由用户服务校验会话，跨服务转发时使用校验结果中的用户 ID。
        bool AuthorizeUser(UserService_Stub &stub, const std::string &request_id, const std::string &session_id, httplib::Response &response, std::string *user_id = nullptr)
        {
            chat2Data::IsSessionValidRequest request;
            request.set_request_id(request_id);
            request.set_session_id(session_id);
            chat2Data::IsSessionValidResponse auth;
            // 发起 RPC 调用，校验会话是否有效
            if (!CallUser(stub, &UserService_Stub::IsSessionValid, request, auth, response))
                return false;
            if (auth.error_code() != static_cast<int>(ErrorCode::SUCCESS))
            {
                Reply(response, 200, request_id, auth.error_code(), auth.error_msg());
                return false;
            }
            // 若会话无效，则返回 401 错误
            if (!auth.valid())
            {
                ReplyError(response, 401, request_id, ErrorCode::USER_SESSION_NOT_FOUND);
                return false;
            }
            if (user_id)
            {
                if (auth.user_id().empty())
                {
                    ReplyError(response, 502, request_id, ErrorCode::GATEWAY_USER_RPC_FAILED);
                    return false;
                }
                *user_id = auth.user_id();
            }
            return true;
        }

        /**
         * @brief 转发 UserService RPC 请求，封装 stub 调用、结果序列化与 HTTP 返回
         * @tparam Request RPC 请求消息类型（protobuf 消息）
         * @tparam Response RPC 响应消息类型（protobuf 消息）
         * @param channels 服务通道管理器，用于获取 UserService 连接通道
         * @param response httplib HTTP 响应对象，用于填充返回给前端的 JSON
         * @param request 入参，protobuf 封装的 RPC 请求体
         * @param has_fields 是否校验 request 存在有效字段（可选业务校验标记）
         * @param method UserService_Stub 的成员函数指针，指向具体 RPC 方法
         * @param make_result 回调函数，将 RPC Response 转为 Json::Value；为空时使用默认组装逻辑
         * @param session_id 可选会话 ID，提供时先校验会话。
         * @param timeout_ms RPC 超时，默认沿用信道设置。
         */
        template <typename Request, typename Response>
        void ForwardUser(SvcChannels &channels, httplib::Response &response,
                         const Request &request, bool has_fields,
                         UserMethod<Request, Response> method,
                         Json::Value (*make_result)(const Response &) = nullptr,
                         const std::string *session_id = nullptr, int timeout_ms = -1)
        {
            const auto &request_id = request.request_id();
            // 若请求体缺少必要字段，则返回 400 错误
            if (request_id.empty() || !has_fields)
            {
                ReplyError(response, 400, request_id, ErrorCode::USER_INVALID_INPUT);
                return;
            }

            // 获取用户服务的信道，若不存在则返回 503 错误
            const auto channel = channels.getNode(FLAGS_user_service);
            if (!channel)
            {
                ReplyError(response, 503, request_id, ErrorCode::GATEWAY_USER_RPC_FAILED);
                return;
            }
            // 创建用户服务存根，若需要会话验证则先调用 AuthorizeUser，再调用指定的 RPC 方法
            UserService_Stub stub(channel.get());
            if (session_id && !AuthorizeUser(stub, request_id, *session_id, response))
                return;
            // 发起 RPC 调用，若失败则返回 502 错误
            Response result;
            if (!CallUser(stub, method, request, result, response, timeout_ms))
                return;
            // 将 RPC 调用结果封装为 JSON 对象，若调用成功且提供了结果转换函数，则调用该函数生成结果对象
            Json::Value data;
            if (result.error_code() == static_cast<int>(ErrorCode::SUCCESS) && make_result)
                data = make_result(result);
            Reply(response, 200, request_id, result.error_code(), result.error_msg(), data);
        }

        template <typename Request, typename Response>
        using FileMethod = void (FileService_Stub::*)(google::protobuf::RpcController *, const Request *, Response *, google::protobuf::Closure *);

        // 先由用户服务校验会话，再用返回的用户 ID 调用文件服务。
        template <typename Request, typename Response>
        bool CallFile(SvcChannels &channels, httplib::Response &http_response, Request &request, bool has_fields, FileMethod<Request, Response> method, Response &result, brpc::Controller &controller, std::string_view attachment = {})
        {
            const auto &request_id = request.request_id();
            if (request_id.empty() || request.session_id().empty() || !has_fields)
            {
                ReplyError(http_response, 400, request_id, ErrorCode::FILE_INVALID_INPUT);
                return false;
            }
            // 获取用户服务信道，若不存在则返回 503 错误
            const auto user_channel = channels.getNode(FLAGS_user_service);
            if (!user_channel)
            {
                ReplyError(http_response, 503, request_id, ErrorCode::GATEWAY_USER_RPC_FAILED);
                return false;
            }
            UserService_Stub user(user_channel.get());
            std::string user_id;
            // 若会话无效则返回 401 错误
            if (!AuthorizeUser(user, request_id, request.session_id(), http_response, &user_id))
                return false;
            request.set_user_id(std::move(user_id));
            // 获取文件服务信道，若不存在则返回 503 错误
            const auto file_channel = channels.getNode(FLAGS_file_service);
            if (!file_channel)
            {
                ReplyError(http_response, 503, request_id, ErrorCode::GATEWAY_FILE_RPC_FAILED);
                return false;
            }

            FileService_Stub files(file_channel.get());
            // 上传等写操作由调用方决定重试，网关不进行重试
            controller.set_max_retry(0);
            // 若附件不为空，则将 HTTP 请求体作为 brpc 附件传给文件服务
            if (!attachment.empty() && controller.request_attachment().append(attachment.data(), attachment.size()) != 0)
            {
                ReplyError(http_response, 500, request_id, ErrorCode::GATEWAY_FILE_RPC_FAILED);
                return false;
            }
            (files.*method)(&controller, &request, &result, nullptr);
            if (controller.Failed() || result.request_id() != request_id)
            {
                WRN("调用文件 RPC 失败，请求 ID {}，RPC 错误码 {}", request_id, controller.ErrorCode());
                ReplyError(http_response, 502, request_id, ErrorCode::GATEWAY_FILE_RPC_FAILED);
                return false;
            }
            if (result.error_code() != static_cast<int>(ErrorCode::SUCCESS))
            {
                Reply(http_response, 200, request_id, result.error_code(), result.error_msg());
                return false;
            }
            return true;
        }

        // 转发文件 RPC 请求，并将成功结果转换为 JSON 返回给前端。
        template <typename Request, typename Response>
        void ForwardFile(SvcChannels &channels, httplib::Response &response,
                         Request &request, bool has_fields, FileMethod<Request, Response> method,
                         Json::Value (*make_result)(const Response &) = nullptr, std::string_view attachment = {})
        {
            Response result;
            brpc::Controller controller;
            if (CallFile(channels, response, request, has_fields, method, result, controller, attachment))
                Reply(response, 200, request.request_id(), result.error_code(), result.error_msg(), make_result ? make_result(result) : Json::Value{});
        }

        // 将文件登记或上传成功后返回的文件 ID 封装为 JSON 对象。
        template <typename Response>
        Json::Value FileIdResult(const Response &response)
        {
            Json::Value data(Json::objectValue);
            data["fileId"] = response.result().file_id();
            return data;
        }

        // Excel 和 SQLite 上传共用附件限制，将 HTTP 原件字节直接交给文件 RPC。
        template <typename Request, typename Response>
        void ForwardFileUpload(SvcChannels &channels, const httplib::Request &request, httplib::Response &response, Request &rpc, bool has_file, FileMethod<Request, Response> method)
        {
            constexpr std::size_t kMaxAttachmentSize = 10 * 1024 * 1024; // 设置最大大小为10MB；
            if (request.body.size() > kMaxAttachmentSize)
            {
                ReplyError(response, 413, rpc.request_id(), ErrorCode::FILE_INVALID_INPUT);
                return;
            }

            const auto content_type = request.get_header_value("Content-Type");
            const auto mime = std::string_view(content_type).substr(0, content_type.find(';'));
            // 若有文件上传，则将 HTTP 请求体作为 brpc 附件传给文件服务
            const bool has_fields = has_file && !request.body.empty() && Utils::ToAsciiLower(Utils::TrimAsciiWhitespace(mime)) == "application/octet-stream";
            ForwardFile(channels, response, rpc, has_fields, method, FileIdResult<Response>, request.body);
        }

        // 将文件 ID、名称、大小和上传时间转换为详情与列表共用的 JSON 字段。
        template <typename Item>
        Json::Value FileFields(const Item &item)
        {
            Json::Value data(Json::objectValue);
            data["fileId"] = item.file_id();
            data["fileName"] = item.file_name();
            data["fileSize"] = Json::Int64(item.file_size());
            data["uploadTime"] = Json::Int64(item.upload_time());
            return data;
        }

        // 在文件公共字段中补充后缀，组织获取文件详情接口的响应数据。
        Json::Value FileInfoResult(const chat2Data::GetFileInfoResponse &response)
        {
            auto data = FileFields(response.result());
            data["fileExt"] = response.result().file_ext();
            return data;
        }

        // 将当前用户的文件记录转换为 JSON 数组，组织文件列表接口的响应数据。
        Json::Value FileListResult(const chat2Data::GetFileListResponse &response)
        {
            Json::Value data(Json::objectValue);
            auto &list = data["fileList"] = Json::Value(Json::arrayValue);
            for (const auto &file : response.result().file_list())
                list.append(FileFields(file));
            return data;
        }

        // 保留工作表和单元格顺序，按前端约定将每行 cells 展开为字符串数组。
        Json::Value ExcelPreviewResult(const chat2Data::PreviewExcelResponse &response)
        {
            // 1. 读取 RPC 返回的预览结果，并创建 JSON 根对象。
            const auto &result = response.result();
            Json::Value data(Json::objectValue);

            // 2. 写入文件基本信息，供前端展示文件详情
            data["fileId"] = result.file_id();
            data["fileName"] = result.file_name();
            data["fileSize"] = Json::Int64(result.file_size());
            data["fileExt"] = result.file_ext();

            // 3. 初始化工作表数组，按 RPC 返回顺序逐张转换
            auto &sheets = data["excelData"]["sheets"] = Json::Value(Json::arrayValue);
            for (const auto &sheet : result.excel_data().sheets())
            {
                Json::Value item(Json::objectValue);

                // 4. 写入当前工作表的分页信息和列名
                item["name"] = sheet.name();
                item["totalRows"] = Json::Int64(sheet.total_rows());
                item["colCount"] = sheet.col_count();
                item["currentPage"] = sheet.current_page();
                item["totalPages"] = Json::Int64(sheet.total_pages());
                item["pageSize"] = sheet.page_size();

                auto &columns = item["columns"] = Json::Value(Json::arrayValue);
                for (const auto &column : sheet.columns())
                    columns.append(column);

                // 5. 将每行单元格展开为数组，完成当前工作表后追加到结果中。
                auto &rows = item["data"] = Json::Value(Json::arrayValue);
                for (const auto &row : sheet.data())
                {
                    Json::Value cells(Json::arrayValue);
                    // 追加每行的单元格内容，保持顺序
                    for (const auto &cell : row.cells())
                        cells.append(cell);
                    rows.append(std::move(cells)); // 追加当前行到工作表数据
                }
                sheets.append(std::move(item)); // 追加当前工作表到结果数组
            }
            return data;
        }

        // 构造下载响应的 Content-Disposition 头，兼容 ASCII 文件名并保留 UTF-8 原名。
        std::string DownloadDisposition(const std::string &filename)
        {
            // ASCII 文件名供旧客户端使用，filename* 保留 UTF-8 原名。
            constexpr char hex[] = "0123456789ABCDEF";
            std::string ascii;
            std::string encoded;
            for (const unsigned char ch : filename)
            {
                ascii += ch >= 0x20 && ch < 0x7f && ch != '"' && ch != '\\' ? static_cast<char>(ch) : '_';
                if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                    ch == '.' || ch == '-' || ch == '_')
                {
                    encoded += static_cast<char>(ch);
                }
                else
                {
                    encoded += '%';
                    encoded += hex[ch >> 4];
                    encoded += hex[ch & 0x0f];
                }
            }
            return "attachment; filename=\"" + ascii + "\"; filename*=UTF-8''" + encoded;
        }

        // 将会话信息封装为 JSON 对象
        template <typename Response>
        Json::Value SessionResult(const Response &response)
        {
            Json::Value data(Json::objectValue);
            data["sessionId"] = response.session_id();
            return data;
        }

        // HTTP 响应只携带验证码 ID，验证码由通知服务通过邮件交付。
        Json::Value CodeResult(const chat2Data::GetCodeResponse &response)
        {
            Json::Value data(Json::objectValue);
            data["codeId"] = response.code_id();
            return data;
        }

        // 将用户信息封装为 JSON 对象
        Json::Value UserInfoResult(const chat2Data::GetUserInfoResponse &response)
        {
            const auto &info = response.user_info(); // 先读取用户信息
            Json::Value data(Json::objectValue);
            auto &user = data["userInfo"];
            user["userId"] = info.user_id();
            user["nickname"] = info.nickname();
            user["email"] = info.email();
            return data;
        }
    }

    GatewayServiceImpl::GatewayServiceImpl(std::shared_ptr<SvcChannels> channels)
        : _channels(std::move(channels))
    {
        INF("初始化网关接口");
    }

    void GatewayServiceImpl::BindRoutes(httplib::Server &server)
    {
        INF("绑定网关路由");
        // 用户接口
        server.Post("/api/user/valid/nickname", [this](const httplib::Request &request, httplib::Response &response)
                    { ValidateNickname(request, response); });
        server.Post("/api/user/valid/email", [this](const httplib::Request &request, httplib::Response &response)
                    { ValidateEmail(request, response); });
        server.Post("/api/user/register", [this](const httplib::Request &request, httplib::Response &response)
                    { RegisterUser(request, response); });
        server.Post("/api/user/session/login", [this](const httplib::Request &request, httplib::Response &response)
                    { SessionLogin(request, response); });
        server.Post("/api/user/passwd/login", [this](const httplib::Request &request, httplib::Response &response)
                    { PasswordLogin(request, response); });
        server.Post("/api/user/code", [this](const httplib::Request &request, httplib::Response &response)
                    { GetVerificationCode(request, response); });
        server.Post("/api/user/vcode/login", [this](const httplib::Request &request, httplib::Response &response)
                    { VerificationCodeLogin(request, response); });
        server.Post("/api/user/logout", [this](const httplib::Request &request, httplib::Response &response)
                    { Logout(request, response); });
        server.Get("/api/user/info", [this](const httplib::Request &request, httplib::Response &response)
                   { GetUserInfo(request, response); });

        // 文件接口
        server.Post("/api/file/upload/info", [this](const httplib::Request &request, httplib::Response &response)
                    { UploadFileInfo(request, response); });
        server.Get("/api/file/info", [this](const httplib::Request &request, httplib::Response &response)
                   { GetFileInfo(request, response); });
        server.Post("/api/file/upload", [this](const httplib::Request &request, httplib::Response &response)
                    { UploadFile(request, response); });
        server.Get("/api/file/download", [this](const httplib::Request &request, httplib::Response &response)
                   { DownloadFile(request, response); });
        server.Delete(R"(/api/file/([^/]+))", [this](const httplib::Request &request, httplib::Response &response)
                      { DeleteFile(request, response); });
        server.Post("/api/file/preview", [this](const httplib::Request &request, httplib::Response &response)
                    { PreviewExcel(request, response); });
        server.Post("/api/file/list", [this](const httplib::Request &request, httplib::Response &response)
                    { GetFileList(request, response); });
        server.Post("/api/file/chat/map", [this](const httplib::Request &request, httplib::Response &response)
                    { AssociateFileWithSession(request, response); });
        server.Post("/api/file/sqlite/upload", [this](const httplib::Request &request, httplib::Response &response)
                    { UploadSQLiteFile(request, response); });

        // 数据库接口
        server.Post("/api/db/connect", [this](const httplib::Request &request, httplib::Response &response)
                    { ConnectDatabase(request, response); });
        server.Get("/api/db/tables", [this](const httplib::Request &request, httplib::Response &response)
                   { ListDatabaseTables(request, response); });
        server.Post("/api/db/disconnect", [this](const httplib::Request &request, httplib::Response &response)
                    { DisconnectDatabase(request, response); });
        server.Post("/api/db/table/data", [this](const httplib::Request &request, httplib::Response &response)
                    { GetTableData(request, response); });
        server.Post("/api/db/connection/status", [this](const httplib::Request &request, httplib::Response &response)
                    { GetConnectionStatus(request, response); });

        // AI 接口
        server.Post("/api/ai/models", [this](const httplib::Request &request, httplib::Response &response)
                    { GetModels(request, response); });
        server.Post("/api/ai/session/create", [this](const httplib::Request &request, httplib::Response &response)
                    { CreateChatSession(request, response); });
        server.Post("/api/ai/chatSessionLists", [this](const httplib::Request &request, httplib::Response &response)
                    { GetChatSessions(request, response); });
        server.Post("/api/ai/history", [this](const httplib::Request &request, httplib::Response &response)
                    { GetChatHistory(request, response); });
        server.Post("/api/ai/delete", [this](const httplib::Request &request, httplib::Response &response)
                    { DeleteChatSession(request, response); });
        server.Post("/api/ai/sendStreamMessage", [this](const httplib::Request &request, httplib::Response &response)
                    { SendStreamMessage(request, response); });

        server.Get("/health", [](const httplib::Request &, httplib::Response &response)
                   {
                        DBG("处理健康检测请求");
                        const auto now = std::chrono::system_clock::now().time_since_epoch();// 获取当前时间戳
                        const auto timestamp = std::chrono::duration_cast<std::chrono::seconds>(now).count();// 将时间戳转换为秒数
                        response.set_content("{\"status\":\"healthy\",\"service\":\"GatewayService\",\"timestamp\":" + std::to_string(timestamp) + "}","application/json; charset=utf-8"); });
    }

    // 下面的实现流程大致都一样，读取 HTTP 请求体->解析 JSON 字段->构造 RPC 请求
    // ->调用 ForwardUser 转发给用户服务->最后返回结果
    void GatewayServiceImpl::ValidateNickname(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::ValidNicknameRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_nickname(Utils::ReadJsonString(body, "nickname"));
        ForwardUser(*_channels, response, rpc, !rpc.nickname().empty(), &UserService_Stub::ValidNickname);
    }

    void GatewayServiceImpl::ValidateEmail(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::ValidEmailRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_email(Utils::ReadJsonString(body, "email"));
        ForwardUser(*_channels, response, rpc, !rpc.email().empty(), &UserService_Stub::ValidEmail);
    }

    void GatewayServiceImpl::RegisterUser(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::UserRegisterRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_nickname(Utils::ReadJsonString(body, "nickname"));
        rpc.set_email(Utils::ReadJsonString(body, "email"));
        rpc.set_password(Utils::ReadJsonString(body, "password"));
        const bool has_fields = !rpc.nickname().empty() && !rpc.email().empty() && !rpc.password().empty();
        ForwardUser(*_channels, response, rpc, has_fields, &UserService_Stub::UserRegister);
    }

    void GatewayServiceImpl::SessionLogin(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::SessionLoginRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_session_id(Utils::ReadJsonString(body, "sessionId"));
        ForwardUser(*_channels, response, rpc, !rpc.session_id().empty(), &UserService_Stub::SessionLogin);
    }

    void GatewayServiceImpl::PasswordLogin(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::PasswdLoginRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_nickname(Utils::ReadJsonString(body, "nickname"));
        rpc.set_password(Utils::ReadJsonString(body, "password"));
        const bool has_fields = !rpc.nickname().empty() && !rpc.password().empty();
        // 注意这里 PasswordLogin 需要返回 sessionId
        ForwardUser(*_channels, response, rpc, has_fields, &UserService_Stub::PasswdLogin, SessionResult<chat2Data::PasswdLoginResponse>);
    }

    void GatewayServiceImpl::GetVerificationCode(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::GetCodeRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_email(Utils::ReadJsonString(body, "email"));
        // 超时覆盖用户服务等待 SMTP 投递结果及处理 Redis 记录的时间
        ForwardUser(*_channels, response, rpc, !rpc.email().empty(), &UserService_Stub::GetCode, CodeResult, nullptr, FLAGS_get_code_rpc_timeout_ms);
    }

    void GatewayServiceImpl::VerificationCodeLogin(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::VcodeLoginRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_email(Utils::ReadJsonString(body, "email"));
        rpc.set_code_id(Utils::ReadJsonString(body, "codeId"));
        rpc.set_verify_code(Utils::ReadJsonString(body, "verifyCode"));
        const bool has_fields = !rpc.email().empty() && !rpc.code_id().empty() && !rpc.verify_code().empty();
        ForwardUser(*_channels, response, rpc, has_fields, &UserService_Stub::VcodeLogin, SessionResult<chat2Data::VcodeLoginResponse>);
    }

    void GatewayServiceImpl::Logout(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::LogoutRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_session_id(Utils::ReadJsonString(body, "sessionId"));
        // Logout 需要校验会话是否有效，因此传入 session_id
        ForwardUser<chat2Data::LogoutRequest, chat2Data::LogoutResponse>(*_channels, response, rpc, !rpc.session_id().empty(), &UserService_Stub::Logout, nullptr, &rpc.session_id());
    }

    void GatewayServiceImpl::GetUserInfo(const httplib::Request &request, httplib::Response &response)
    {
        chat2Data::GetUserInfoRequest rpc;
        rpc.set_request_id(request.get_param_value("requestId"));
        rpc.set_session_id(request.get_param_value("sessionId"));
        // GetUserInfo 需要校验会话是否有效，因此传入 session_id
        ForwardUser(*_channels, response, rpc, !rpc.session_id().empty(), &UserService_Stub::GetUserInfo, UserInfoResult, &rpc.session_id());
    }

    void GatewayServiceImpl::UploadFileInfo(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        const auto &info = body["fileInfo"];
        chat2Data::UploadFileInfoRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_session_id(Utils::ReadJsonString(body, "sessionId"));
        const bool has_info = info.isObject() && info["fileSize"].isInt64();
        if (has_info)
        {
            auto *file = rpc.mutable_file_info();
            file->set_file_name(Utils::ReadJsonString(info, "fileName"));
            file->set_file_size(info["fileSize"].asInt64());
            file->set_file_ext(Utils::ReadJsonString(info, "fileExt"));
        }
        ForwardFile(*_channels, response, rpc, has_info, &FileService_Stub::UploadFileInfo, FileIdResult<chat2Data::UploadFileInfoResponse>);
    }

    void GatewayServiceImpl::GetFileInfo(const httplib::Request &request, httplib::Response &response)
    {
        chat2Data::GetFileInfoRequest rpc;
        rpc.set_request_id(request.get_param_value("requestId"));
        rpc.set_session_id(request.get_param_value("sessionId"));
        rpc.set_file_id(request.get_param_value("fileId"));
        ForwardFile(*_channels, response, rpc, !rpc.file_id().empty(), &FileService_Stub::GetFileInfo, FileInfoResult);
    }

    void GatewayServiceImpl::UploadFile(const httplib::Request &request, httplib::Response &response)
    {
        chat2Data::UploadFileRequest rpc;
        rpc.set_request_id(request.get_param_value("requestId"));
        rpc.set_session_id(request.get_param_value("sessionId"));
        // 沿用登记返回的文件 ID，附件随本次请求交给文件服务完成入库。
        rpc.set_file_id(request.get_param_value("fileId"));
        ForwardFileUpload(*_channels, request, response, rpc, !rpc.file_id().empty(), &FileService_Stub::UploadFile);
    }

    void GatewayServiceImpl::DownloadFile(const httplib::Request &request, httplib::Response &response)
    {
        chat2Data::DownloadFileRequest rpc;
        rpc.set_request_id(request.get_param_value("requestId"));
        rpc.set_session_id(request.get_param_value("sessionId"));
        rpc.set_file_id(request.get_param_value("fileId"));
        chat2Data::DownloadFileResponse result;
        brpc::Controller controller;
        if (!CallFile(*_channels, response, rpc, !rpc.file_id().empty(), &FileService_Stub::DownloadFile, result, controller))
            return;
        if (result.file_name().empty() || controller.response_attachment().empty())
        {
            ReplyError(response, 502, rpc.request_id(), ErrorCode::GATEWAY_FILE_RPC_FAILED);
            return;
        }

        response.set_header("Content-Disposition", DownloadDisposition(result.file_name()));            // 设置下载文件名，兼容 ASCII 和 UTF-8
        response.set_header("Cache-Control", "no-store");                                               // 禁止缓存，避免敏感文件被浏览器或中间代理缓存
        response.set_content(controller.response_attachment().to_string(), "application/octet-stream"); // 设置 Content-Type 为二进制流
    }

    void GatewayServiceImpl::DeleteFile(const httplib::Request &request, httplib::Response &response)
    {
        chat2Data::DeleteFileRequest rpc;
        rpc.set_request_id(request.get_param_value("requestId"));
        rpc.set_session_id(request.get_param_value("sessionId"));
        // 路由捕获路径中的业务文件 ID，资源清理及占用判断交给文件服务。
        rpc.set_file_id(request.matches[1].str());
        ForwardFile(*_channels, response, rpc, true, &FileService_Stub::DeleteFile);
    }

    void GatewayServiceImpl::PreviewExcel(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::PreviewExcelRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_session_id(Utils::ReadJsonString(body, "sessionId"));
        rpc.set_file_id(Utils::ReadJsonString(body, "fileId"));

        // 判断请求体中是否包含有效的 sheetName、page 和 pageSize 字段，如果有则设置到 RPC 请求中，没有设置则使用默认值
        const bool has_fields = !rpc.file_id().empty() &&
                                (!body.isMember("sheetName") || body["sheetName"].isString()) &&
                                (!body.isMember("page") || body["page"].isInt()) &&
                                (!body.isMember("pageSize") || body["pageSize"].isInt());
        if (has_fields)
        {
            rpc.set_sheet_name(Utils::ReadJsonString(body, "sheetName"));
            rpc.set_page_number(body["page"].asInt());
            rpc.set_page_size(body["pageSize"].asInt());
        }
        ForwardFile(*_channels, response, rpc, has_fields, &FileService_Stub::PreviewExcel, ExcelPreviewResult);
    }

    void GatewayServiceImpl::GetFileList(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::GetFileListRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_session_id(Utils::ReadJsonString(body, "sessionId"));
        ForwardFile(*_channels, response, rpc, true, &FileService_Stub::GetFileList, FileListResult);
    }

    void GatewayServiceImpl::AssociateFileWithSession(const httplib::Request &request, httplib::Response &response)
    {
        ReplyNotImplemented(request, response);
    }

    void GatewayServiceImpl::UploadSQLiteFile(const httplib::Request &request, httplib::Response &response)
    {
        chat2Data::UploadSQLiteFileRequest rpc;
        rpc.set_request_id(request.get_param_value("requestId"));
        rpc.set_session_id(request.get_param_value("sessionId"));
        rpc.set_filename(request.get_param_value("filename"));
        ForwardFileUpload(*_channels, request, response, rpc, !rpc.filename().empty(), &FileService_Stub::UploadSQLiteFile);
    }

    void GatewayServiceImpl::ConnectDatabase(const httplib::Request &request, httplib::Response &response)
    {
        ReplyNotImplemented(request, response);
    }

    void GatewayServiceImpl::ListDatabaseTables(const httplib::Request &request, httplib::Response &response)
    {
        ReplyNotImplemented(request, response);
    }

    void GatewayServiceImpl::DisconnectDatabase(const httplib::Request &request, httplib::Response &response)
    {
        ReplyNotImplemented(request, response);
    }

    void GatewayServiceImpl::GetTableData(const httplib::Request &request, httplib::Response &response)
    {
        ReplyNotImplemented(request, response);
    }

    void GatewayServiceImpl::GetConnectionStatus(const httplib::Request &request, httplib::Response &response)
    {
        ReplyNotImplemented(request, response);
    }

    void GatewayServiceImpl::GetModels(const httplib::Request &request, httplib::Response &response)
    {
        ReplyNotImplemented(request, response);
    }

    void GatewayServiceImpl::CreateChatSession(const httplib::Request &request, httplib::Response &response)
    {
        ReplyNotImplemented(request, response);
    }

    void GatewayServiceImpl::GetChatSessions(const httplib::Request &request, httplib::Response &response)
    {
        ReplyNotImplemented(request, response);
    }

    void GatewayServiceImpl::GetChatHistory(const httplib::Request &request, httplib::Response &response)
    {
        ReplyNotImplemented(request, response);
    }

    void GatewayServiceImpl::DeleteChatSession(const httplib::Request &request, httplib::Response &response)
    {
        ReplyNotImplemented(request, response);
    }

    void GatewayServiceImpl::SendStreamMessage(const httplib::Request &request, httplib::Response &response)
    {
        ReplyNotImplemented(request, response);
    }
}

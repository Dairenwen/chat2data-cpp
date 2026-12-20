#include "gatewayServiceImpl.hpp"
#include "dbService.pb.h"
#include "aiService.pb.h"
#include <brpc/stream.h>
#include <condition_variable>
#include <deque>
#include <mutex>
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
DECLARE_string(db_service);
DECLARE_string(ai_service);
DECLARE_int32(get_code_rpc_timeout_ms);

namespace chat2data
{
    namespace
    {
        using chat2Data::DatabaseService_Stub;
        using chat2data::ErrorCode;
        using chat2Data::FileService_Stub;
        using chat2Data::UserService_Stub;
        using chat2data::Utils;

        constexpr int kConnectionCleanupTimeoutMs = 5000; // 退出登录或断开连接时等待数据库服务清理资源时间

        // 构造 HTTP JSON 响应的公共字段
        Json::Value ReplyFields(const std::string &request_id, int code, const std::string &message)
        {
            Json::Value body(Json::objectValue);
            body["requestId"] = request_id;
            body["errorCode"] = code;
            body["errorMsg"] = message;
            return body;
        }

        void ReplyJson(httplib::Response &response, int status, const Json::Value &body)
        {
            const auto json = BreezeUtil::JSON::serialize(body);
            response.status = json ? status : 500;
            if (json)
                response.set_content(*json, "application/json; charset=utf-8");
        }

        // 将 RPC 业务结果放入公共 HTTP 响应，按接口约定添加 result。
        void Reply(httplib::Response &response, int status, const std::string &request_id, int code, const std::string &message, const Json::Value &result = {})
        {
            auto body = ReplyFields(request_id, code, message);
            if (!result.isNull())
                body["result"] = result;
            ReplyJson(response, status, body);
        }

        // 将错误码和错误信息封装为 HTTP 响应
        void ReplyError(httplib::Response &response, int status, const std::string &request_id, ErrorCode code)
        {
            Reply(response, status, request_id, static_cast<int>(code), chat2data::error2String(code));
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

        // 由用户服务校验会话，跨服务转发时使用校验结果中的用户 ID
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

        // 文件和数据库服务都使用用户服务确认的身份。
        bool ReadAuthorizedUser(SvcChannels &channels, const std::string &request_id, const std::string &session_id, httplib::Response &response, std::string &user_id)
        {
            const auto channel = channels.getNode(FLAGS_user_service);
            if (!channel)
            {
                ReplyError(response, 503, request_id, ErrorCode::GATEWAY_USER_RPC_FAILED);
                return false;
            }
            UserService_Stub user(channel.get());
            return AuthorizeUser(user, request_id, session_id, response, &user_id);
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
            std::string user_id;
            if (!ReadAuthorizedUser(channels, request_id, request.session_id(), http_response, user_id))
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
        void ForwardFile(SvcChannels &channels, httplib::Response &response, Request &request, bool has_fields, FileMethod<Request, Response> method,
                         Json::Value (*make_result)(const Response &) = nullptr, std::string_view attachment = {})
        {
            Response result;
            brpc::Controller controller;
            if (CallFile(channels, response, request, has_fields, method, result, controller, attachment))
                Reply(response, 200, request.request_id(), result.error_code(), result.error_msg(), make_result ? make_result(result) : Json::Value{});
        }

        template <typename Request, typename Response>
        using DatabaseMethod = void (DatabaseService_Stub::*)(google::protobuf::RpcController *, const Request *, Response *, google::protobuf::Closure *);

        // 转发已填入可信用户身份的数据库请求，业务失败沿用数据库服务的错误响应。
        template <typename Request, typename Response>
        bool CallTrustedDatabase(SvcChannels &channels, httplib::Response &response, const Request &request, DatabaseMethod<Request, Response> method, Response &result, int timeout_ms = -1)
        {
            const auto &request_id = request.request_id();
            const auto channel = channels.getNode(FLAGS_db_service);
            if (!channel)
            {
                ReplyError(response, 503, request_id, ErrorCode::GATEWAY_DB_RPC_FAILED);
                return false;
            }

            brpc::Controller controller;
            if (timeout_ms > 0)
                controller.set_timeout_ms(timeout_ms);
            controller.set_max_retry(0);
            DatabaseService_Stub database(channel.get());
            (database.*method)(&controller, &request, &result, nullptr);
            if (controller.Failed() || result.request_id() != request_id)
            {
                WRN("调用数据库 RPC 失败，请求 ID {}，RPC 错误码 {}", request_id, controller.ErrorCode());
                ReplyError(response, 502, request_id, ErrorCode::GATEWAY_DB_RPC_FAILED);
                return false;
            }
            if (result.error_code() != static_cast<int>(ErrorCode::SUCCESS))
            {
                Reply(response, 200, request_id, result.error_code(), result.error_msg());
                return false;
            }
            return true;
        }

        // HTTP 数据库接口先校验登录会话，再转发请求
        template <typename Request, typename Response>
        bool CallDatabase(SvcChannels &channels, httplib::Response &response, Request &request, bool has_fields, DatabaseMethod<Request, Response> method, Response &result)
        {
            const auto &request_id = request.request_id();
            if (request_id.empty() || request.session_id().empty() || !has_fields)
            {
                ReplyError(response, 400, request_id, ErrorCode::DB_INVALID_INPUT);
                return false;
            }

            std::string user_id;
            if (!ReadAuthorizedUser(channels, request_id, request.session_id(), response, user_id))
                return false;
            request.set_user_id(std::move(user_id));
            return CallTrustedDatabase(channels, response, request, method, result);
        }

        template <typename Request, typename Response>
        void ForwardDatabase(SvcChannels &channels, httplib::Response &response, Request &request, bool has_fields, DatabaseMethod<Request, Response> method, Json::Value (*make_result)(const Response &) = nullptr)
        {
            Response result;
            if (CallDatabase(channels, response, request, has_fields, method, result))
                Reply(response, 200, request.request_id(), result.error_code(), result.error_msg(), make_result ? make_result(result) : Json::Value{});
        }

        // 根据 HTTP 数据库类型填充对应的 proto 配置分支
        bool ReadDatabaseConfig(const Json::Value &database, chat2Data::DatabaseConfig &result)
        {
            const auto type = Utils::ReadJsonString(database, "type");
            if (type == "MySQL")
            {
                const auto &config = database["MySQL"];
                if (!config.isObject() || !config["port"].isUInt() ||
                    (config.isMember("password") && !config["password"].isString()) ||
                    (config.isMember("charset") && !config["charset"].isString()))
                    return false;

                const auto port = config["port"].asUInt();
                if (port == 0 || port > 65535)
                    return false;

                result.set_type(chat2Data::DATABASE_TYPE_MYSQL);
                auto *mysql = result.mutable_mysql_config();
                mysql->set_host(Utils::ReadJsonString(config, "host"));
                mysql->set_port(port);
                mysql->set_name(Utils::ReadJsonString(config, "name"));
                mysql->set_username(Utils::ReadJsonString(config, "username"));
                mysql->set_password(Utils::ReadJsonString(config, "password"));
                mysql->set_charset(Utils::ReadJsonString(config, "charset"));
                return !mysql->host().empty() && !mysql->name().empty() && !mysql->username().empty();
            }
            if (type == "SQLite")
            {
                const auto &config = database["SQLite"];
                if (!config.isObject() || !config["readonly"].isBool())
                    return false;

                result.set_type(chat2Data::DATABASE_TYPE_SQLITE);
                auto *sqlite = result.mutable_sqlite_config();
                sqlite->set_file_id(Utils::ReadJsonString(config, "fileId"));
                sqlite->set_readonly(config["readonly"].asBool());
                return !sqlite->file_id().empty();
            }
            return false;
        }

        Json::Value StringArray(const google::protobuf::RepeatedPtrField<std::string> &strings)
        {
            Json::Value array(Json::arrayValue);
            for (const auto &value : strings)
                array.append(value);
            return array;
        }

        Json::Value DatabaseConnectionResult(const chat2Data::ConnectDatabaseResponse &response)
        {
            Json::Value result(Json::objectValue);
            result["connectionId"] = response.result().connection_id();
            return result;
        }

        Json::Value DatabaseTablesResult(const chat2Data::ListTablesResponse &response)
        {
            Json::Value result(Json::objectValue);
            result["tableList"] = StringArray(response.result().table_list());
            return result;
        }

        // 按 HTTP 契约返回列名、列类型及当前页的字符串单元格。
        Json::Value DatabaseTableDataResult(const chat2Data::GetTableDataResponse &response)
        {
            Json::Value result(Json::objectValue);
            auto &columns = result["tableSchema"]["columnInfo"] = Json::Value(Json::arrayValue);
            for (const auto &column : response.result().table_schema().column_info())
            {
                Json::Value item(Json::objectValue);
                item["name"] = column.name();
                item["type"] = column.type();
                columns.append(std::move(item));
            }

            const auto &data = response.result().table_data();
            result["tableData"]["totalRows"] = Json::UInt64(data.total_rows());
            result["tableData"]["totalPages"] = Json::UInt64(data.total_pages());
            result["tableData"]["currentPage"] = data.current_page();
            result["tableData"]["pageSize"] = data.page_size();
            auto &rows = result["tableData"]["rows"] = Json::Value(Json::arrayValue);
            for (const auto &row : response.result().table_data().rows())
            {
                Json::Value item(Json::objectValue);
                item["cells"] = StringArray(row.cells());
                rows.append(std::move(item));
            }
            return result;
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

        using chat2Data::AIService_Stub;

        // HTTP 入口只接受登录会话，用户身份由用户服务返回。
        template <typename Request>
        std::shared_ptr<brpc::Channel> PrepareAI(SvcChannels &channels, const Json::Value &body,
                                                 httplib::Response &response, Request &rpc, bool valid)
        {
            rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
            rpc.set_session_id(Utils::ReadJsonString(body, "sessionId"));
            if (!valid || rpc.request_id().empty() || rpc.session_id().empty())
            {
                ReplyError(response, 400, rpc.request_id(), ErrorCode::AI_INVALID_INPUT);
                return {};
            }
            std::string user;
            if (!ReadAuthorizedUser(channels, rpc.request_id(), rpc.session_id(), response, user))
                return {};
            rpc.set_user_id(user);
            auto channel = channels.getNode(FLAGS_ai_service);
            if (!channel)
                ReplyError(response, 503, rpc.request_id(), ErrorCode::AI_DEPENDENCY_FAILED);
            return channel;
        }

        // 普通请求和流式握手共用回执校验，业务错误原样返回。
        template <typename Response>
        bool CheckAI(httplib::Response &response, const std::string &id,
                     const brpc::Controller &controller, const Response &result)
        {
            // AI 拒绝握手时 brpc 也会报告流未建立，优先转发本次请求的业务错误。
            if (result.request_id() == id && result.error_code())
            {
                Reply(response, 200, id, result.error_code(), result.error_msg());
                return false;
            }
            if (controller.Failed() || result.request_id() != id)
            {
                WRN("AI RPC 调用失败，请求 ID {}，RPC 错误码 {}", id, controller.ErrorCode());
                ReplyError(response, 502, id, ErrorCode::AI_DEPENDENCY_FAILED);
                return false;
            }
            return true;
        }

        template <typename Request, typename Response>
        void ForwardAI(SvcChannels &channels, const Json::Value &body, httplib::Response &response,
                       Request &rpc, bool valid,
                       void (AIService_Stub::*method)(google::protobuf::RpcController *, const Request *,
                                                      Response *, google::protobuf::Closure *),
                       Json::Value (*make_result)(const Response &) = nullptr)
        {
            auto channel = PrepareAI(channels, body, response, rpc, valid);
            if (!channel)
                return;
            AIService_Stub stub(channel.get());
            brpc::Controller controller;
            controller.set_max_retry(0);
            Response result;
            (stub.*method)(&controller, &rpc, &result, nullptr);
            if (CheckAI(response, rpc.request_id(), controller, result))
                Reply(response, 200, rpc.request_id(), 0, "", make_result ? make_result(result) : Json::Value{});
        }

        const char *SceneName(chat2Data::AIChatSessionType type)
        {
            if (type == chat2Data::AI_CHAT_SESSION_TYPE_DB)
                return "db";
            return type == chat2Data::AI_CHAT_SESSION_TYPE_EXCEL ? "excel" : "plain";
        }

        Json::Value Models(const chat2Data::GetModelsResponse &response)
        {
            Json::Value data;
            auto &list = data["modelList"] = Json::Value(Json::arrayValue);
            for (const auto &model : response.result().model_list())
            {
                auto &item = list.append(Json::Value{});
                item["modelConfigId"] = model.model_config_id();
                item["modelName"] = model.model_name();
                item["modelDesc"] = model.model_desc();
            }
            return data;
        }

        Json::Value CreatedSession(const chat2Data::CreateChatSessionResponse &response)
        {
            Json::Value data;
            data["chatSessionId"] = response.result().chat_session_id();
            data["modelConfigId"] = response.result().model_config_id();
            data["modelName"] = response.result().model_name();
            return data;
        }

        Json::Value Sessions(const chat2Data::GetSessionsResponse &response)
        {
            Json::Value data;
            auto &list = data["chatSessionLists"] = Json::Value(Json::arrayValue);
            for (const auto &session : response.result().chat_session_lists())
            {
                auto &item = list.append(Json::Value{});
                item["chatSessionId"] = session.chat_session_id();
                item["sessionType"] = SceneName(session.session_type());
                item["modelName"] = session.model_name();
                item["title"] = session.title();
                item["createdAt"] = Json::Int64(session.created_at());
                item["updatedAt"] = Json::Int64(session.updated_at());
                item["messageCount"] = session.message_count();
                item["firstUserMessageContent"] = session.first_user_message_content();
            }
            return data;
        }

        // 实时消息和历史使用同一套图表及工具字段，页面刷新后可以直接恢复。
        Json::Value Analysis(const chat2Data::AIAnalysisResult &result)
        {
            Json::Value data;
            auto &charts = data["charts"] = Json::Value(Json::arrayValue);
            for (const auto &chart : result.charts())
            {
                auto &item = charts.append(Json::Value{});
                item["type"] = chart.type() == chat2Data::AI_CHART_TYPE_BAR ? "bar" : "pie";
                item["title"] = chart.title();
                item["data"] = Json::Value(Json::arrayValue);
                for (const auto &point : chart.data())
                {
                    auto &entry = item["data"].append(Json::Value{});
                    entry["name"] = point.name();
                    entry["value"] = point.value();
                }
            }
            return data;
        }

        Json::Value ToolActivity(const chat2Data::AIToolActivity &tool)
        {
            Json::Value data;
            data["id"] = tool.id();
            data["toolName"] = tool.tool_name();
            data["description"] = tool.description();
            data["status"] = tool.status();
            data["result"] = tool.result();
            data["durationMs"] = tool.duration_ms();
            return data;
        }

        Json::Value History(const chat2Data::GetSessionHistoryResponse &response)
        {
            const auto &history = response.result();
            Json::Value data;
            data["fileId"] = history.file_id();
            data["sessionType"] = SceneName(history.session_type());
            data["modelConfigId"] = history.model_config_id();
            data["dbConnectionInfo"] = history.db_connection_info();
            auto &messages = data["messageList"] = Json::Value(Json::arrayValue);
            for (const auto &message : history.message_list())
            {
                auto &item = messages.append(Json::Value{});
                item["id"] = message.id();
                item["modelName"] = message.model_name();
                item["role"] = message.role();
                item["content"] = message.content();
                item["timestamp"] = Json::Int64(message.timestamp());
                if (message.has_analysis_result())
                    item["analysisResult"] = Analysis(message.analysis_result());
                for (const auto &tool : message.tool_activities())
                    item["toolActivities"].append(ToolActivity(tool));
            }
            return data;
        }

        // brpc 在回调线程交付消息，HTTP 线程按顺序取出并写给浏览器。
        class AIStream final : public brpc::StreamInputHandler
        {
        public:
            brpc::StreamId id = brpc::INVALID_STREAM_ID;
            std::shared_ptr<AIStream> callback_owner; // 流关闭回调结束前保持处理对象有效。

            int on_received_messages(brpc::StreamId, butil::IOBuf *const buffers[], std::size_t count) override
            {
                std::lock_guard lock(mutex);
                for (std::size_t i = 0; i < count; ++i)
                {
                    // 浏览器停止读取时限制积压，超限按中断处理。
                    if (queued_bytes + buffers[i]->size() > 4 * 1024 * 1024)
                    {
                        brpc::StreamClose(id);
                        return -1;
                    }
                    queue.push_back(buffers[i]->to_string());
                    queued_bytes += queue.back().size();
                }
                ready.notify_one();
                return 0;
            }

            void on_idle_timeout(brpc::StreamId stream) override { brpc::StreamClose(stream); }

            void on_closed(brpc::StreamId) override
            {
                auto owner = std::move(callback_owner);
                std::lock_guard lock(mutex);
                closed = true;
                ready.notify_one();
            }

            // 每次写出一个事件。模型计算期间用 SSE 注释保活，浏览器断开时停止读取。
            bool Write(httplib::DataSink &sink)
            {
                std::unique_lock lock(mutex);
                if (!ready.wait_for(lock, std::chrono::seconds(5), [&] { return closed || !queue.empty(); }))
                {
                    lock.unlock();
                    return sink.write(": ping\n\n", 8);
                }
                if (queue.empty())
                {
                    sink.done();
                    return true;
                }
                auto bytes = std::move(queue.front());
                queue.pop_front();
                queued_bytes -= bytes.size();
                lock.unlock();

                chat2Data::SendMessageFrame frame;
                if (!frame.ParseFromString(bytes))
                    return false;
                // 只有 AI 完成消息落库后发出的完成帧才能结束一次成功的回答。
                if (frame.has_completed())
                {
                    if (!sink.write("data: [DONE]\n\n", 14))
                        return false;
                    sink.done();
                    return true;
                }
                Json::Value event;
                event["errorCode"] = frame.error().error_code();
                event["errorMsg"] = frame.error().error_msg();
                if (frame.has_analysis_result())
                    event["analysisResult"] = Analysis(frame.analysis_result());
                else if (frame.has_tool_activity())
                    event["toolActivity"] = ToolActivity(frame.tool_activity());
                else
                    event["content"] = frame.content();
                const auto json = BreezeUtil::JSON::serialize(event, false);
                if (!json)
                    return false;
                const auto data = "data: " + *json + "\n\n";
                if (!sink.write(data.data(), data.size()))
                    return false;
                if (frame.has_error())
                    sink.done();
                return true;
            }

        private:
            std::mutex mutex;
            std::condition_variable ready;
            std::deque<std::string> queue; // 等待转成 SSE 的序列化消息。
            std::size_t queued_bytes = 0;
            bool closed = false;
        };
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
        if (rpc.request_id().empty() || rpc.session_id().empty())
        {
            ReplyError(response, 400, rpc.request_id(), ErrorCode::USER_INVALID_INPUT);
            return;
        }

        const auto channel = _channels->getNode(FLAGS_user_service);
        if (!channel)
        {
            ReplyError(response, 503, rpc.request_id(), ErrorCode::GATEWAY_USER_RPC_FAILED);
            return;
        }

        // 先取得可信用户身份，再撤销会话，最后回收该会话建立的连接。
        UserService_Stub user(channel.get());
        std::string user_id;
        if (!AuthorizeUser(user, rpc.request_id(), rpc.session_id(), response, &user_id))
            return;

        chat2Data::LogoutResponse result;
        if (!CallUser(user, &UserService_Stub::Logout, rpc, result, response))
            return;
        if (result.error_code() == static_cast<int>(ErrorCode::SUCCESS))
        {
            chat2Data::DeleteUserAllConnRequest cleanup;
            cleanup.set_request_id(rpc.request_id());
            cleanup.set_user_id(std::move(user_id));
            cleanup.set_session_id(rpc.session_id());
            chat2Data::DeleteUserAllConnResponse cleaned;
            httplib::Response cleanup_response;
            // 已撤销的会话保持退出成功，未确认的连接交给数据库服务定时回收
            if (!CallTrustedDatabase(*_channels, cleanup_response, cleanup, &DatabaseService_Stub::DeleteUserAllConn, cleaned, kConnectionCleanupTimeoutMs))
                WRN("退出后数据库资源清理未确认，请求 ID {}，状态 {}，数据库错误码 {}", rpc.request_id(), cleanup_response.status, cleaned.error_code());
        }
        Reply(response, 200, rpc.request_id(), result.error_code(), result.error_msg());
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
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::HandleFileChatSessionMapRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_session_id(Utils::ReadJsonString(body, "sessionId"));
        rpc.set_file_id(Utils::ReadJsonString(body, "fileId"));
        rpc.set_chat_session_id(Utils::ReadJsonString(body, "chatSessionId"));
        ForwardFile(*_channels, response, rpc, !rpc.file_id().empty() && !rpc.chat_session_id().empty(),
                    &FileService_Stub::HandleFileChatSessionMap);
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
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::ConnectDatabaseRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_session_id(Utils::ReadJsonString(body, "sessionId"));
        const bool has_config = ReadDatabaseConfig(body["database"], *rpc.mutable_database());
        chat2Data::ConnectDatabaseResponse result;
        if (!CallDatabase(*_channels, response, rpc, has_config, &DatabaseService_Stub::ConnectDatabase, result))
            return;

        // 会话可能在建连期间退出。返回连接 ID 前复查，失败时释放刚建立的连接。
        std::string user_id;
        if (!ReadAuthorizedUser(*_channels, rpc.request_id(), rpc.session_id(), response, user_id))
        {
            chat2Data::DisconnectDatabaseRequest cleanup;
            cleanup.set_request_id(rpc.request_id());
            cleanup.set_session_id(rpc.session_id());
            cleanup.set_user_id(rpc.user_id());
            cleanup.set_connection_id(result.result().connection_id());
            chat2Data::DisconnectDatabaseResponse closed;
            httplib::Response cleanup_response;
            if (!CallTrustedDatabase(*_channels, cleanup_response, cleanup, &DatabaseService_Stub::DisconnectDatabase, closed, kConnectionCleanupTimeoutMs))
                WRN("建连后的数据库资源清理未确认，请求 ID {}，状态 {}，数据库错误码 {}", rpc.request_id(), cleanup_response.status, closed.error_code());
            return;
        }
        Reply(response, 200, rpc.request_id(), result.error_code(), result.error_msg(), DatabaseConnectionResult(result));
    }

    void GatewayServiceImpl::ListDatabaseTables(const httplib::Request &request, httplib::Response &response)
    {
        chat2Data::ListTablesRequest rpc;
        rpc.set_request_id(request.get_param_value("requestId"));
        rpc.set_session_id(request.get_param_value("sessionId"));
        rpc.set_connection_id(request.get_param_value("connectionId"));
        ForwardDatabase(*_channels, response, rpc, !rpc.connection_id().empty(), &DatabaseService_Stub::ListTables, DatabaseTablesResult);
    }

    void GatewayServiceImpl::DisconnectDatabase(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::DisconnectDatabaseRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_session_id(Utils::ReadJsonString(body, "sessionId"));
        rpc.set_connection_id(Utils::ReadJsonString(body, "connectionId"));
        ForwardDatabase(*_channels, response, rpc, !rpc.connection_id().empty(), &DatabaseService_Stub::DisconnectDatabase);
    }

    void GatewayServiceImpl::GetTableData(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::GetTableDataRequest rpc;
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_session_id(Utils::ReadJsonString(body, "sessionId"));
        rpc.set_connection_id(Utils::ReadJsonString(body, "connectionId"));
        rpc.set_table_name(Utils::ReadJsonString(body, "tableName"));
        const auto &force_original = body["forceOriginal"];
        const bool has_fields = !rpc.connection_id().empty() && !rpc.table_name().empty() && force_original.isBool()
            && (!body.isMember("pageNumber") || body["pageNumber"].isUInt())
            && (!body.isMember("pageSize") || body["pageSize"].isUInt());
        // false 交给数据库服务决定是否读取备份，为true则强制读取原始数据
        if (has_fields)
        {
            rpc.set_force_original(force_original.asBool());
            if (body.isMember("pageNumber")) rpc.set_page_number(body["pageNumber"].asUInt());
            if (body.isMember("pageSize")) rpc.set_page_size(body["pageSize"].asUInt());
        }
        ForwardDatabase(*_channels, response, rpc, has_fields, &DatabaseService_Stub::GetTableData, DatabaseTableDataResult);
    }

    void GatewayServiceImpl::GetConnectionStatus(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::GetConnTempTablesRequest rpc; // 获取当前连接的临时表列表和修改状态
        rpc.set_request_id(Utils::ReadJsonString(body, "requestId"));
        rpc.set_session_id(Utils::ReadJsonString(body, "sessionId"));
        rpc.set_connection_id(Utils::ReadJsonString(body, "connectionId"));
        chat2Data::GetConnTempTablesResponse result;
        if (!CallDatabase(*_channels, response, rpc, !rpc.connection_id().empty(), &DatabaseService_Stub::GetConnTempTables, result))
            return;

        // 前端直接从顶层读取备份状态，空列表也保留数组类型
        auto reply = ReplyFields(rpc.request_id(), result.error_code(), result.error_msg());
        reply["tempTables"] = StringArray(result.result().temp_tables());
        reply["hasModifications"] = result.result().has_modifications();
        ReplyJson(response, 200, reply);
    }

    void GatewayServiceImpl::GetModels(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::GetModelsRequest rpc;
        ForwardAI(*_channels, body, response, rpc, true, &AIService_Stub::GetModels, Models);
    }

    void GatewayServiceImpl::CreateChatSession(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::CreateChatSessionRequest rpc;
        rpc.set_model_config_id(Utils::ReadJsonString(body, "modelConfigId"));
        rpc.set_title(Utils::ReadJsonString(body, "title"));
        // 创建时固定场景，后续消息按保存的会话类型处理。
        const auto type = Utils::ReadJsonString(body, "sessionType");
        if (type == "excel")
            rpc.set_session_type(chat2Data::AI_CHAT_SESSION_TYPE_EXCEL);
        else if (type == "db")
            rpc.set_session_type(chat2Data::AI_CHAT_SESSION_TYPE_DB);
        else if (type == "plain")
            rpc.set_session_type(chat2Data::AI_CHAT_SESSION_TYPE_PLAIN);
        ForwardAI(*_channels, body, response, rpc, !rpc.model_config_id().empty() && rpc.session_type() != 0,
                  &AIService_Stub::CreateSession, CreatedSession);
    }

    void GatewayServiceImpl::GetChatSessions(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::GetSessionsRequest rpc;
        ForwardAI(*_channels, body, response, rpc, true, &AIService_Stub::GetSessions, Sessions);
    }

    void GatewayServiceImpl::GetChatHistory(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::GetSessionHistoryRequest rpc;
        rpc.set_chat_session_id(Utils::ReadJsonString(body, "chatSessionId"));
        ForwardAI(*_channels, body, response, rpc, !rpc.chat_session_id().empty(), &AIService_Stub::GetSessionHistory, History);
    }

    void GatewayServiceImpl::DeleteChatSession(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::DeleteSessionRequest rpc;
        rpc.set_chat_session_id(Utils::ReadJsonString(body, "chatSessionId"));
        ForwardAI(*_channels, body, response, rpc, !rpc.chat_session_id().empty(), &AIService_Stub::DeleteSession);
    }

    void GatewayServiceImpl::SendStreamMessage(const httplib::Request &request, httplib::Response &response)
    {
        const auto body = Utils::ParseJsonObject(request.body);
        chat2Data::SendMessageRequest rpc;
        rpc.set_chat_session_id(Utils::ReadJsonString(body, "chatSessionId"));
        rpc.set_model_config_id(Utils::ReadJsonString(body, "modelConfigId"));
        rpc.set_message(Utils::ReadJsonString(body, "message"));
        const auto file = Utils::ReadJsonString(body, "fileId");
        const auto connection = Utils::ReadJsonString(body, "connectionId");
        const auto table = Utils::ReadJsonString(body, "tableName");
        const bool valid = !rpc.chat_session_id().empty() && !rpc.message().empty() &&
                           (file.empty() || (connection.empty() && table.empty()));
        auto channel = PrepareAI(*_channels, body, response, rpc, valid);
        if (!channel)
            return;
        if (!file.empty())
            rpc.mutable_excel()->set_file_id(file);
        else if (!connection.empty() || !table.empty())
        {
            rpc.mutable_database()->set_connection_id(connection);
            rpc.mutable_database()->set_table_name(table);
        }

        // 先完成普通 RPC 握手，业务失败仍可返回原有 JSON 错误。
        brpc::Controller controller;
        controller.set_max_retry(0);
        controller.set_timeout_ms(10000);
        auto stream = std::make_shared<AIStream>();
        brpc::StreamOptions options;
        options.handler = stream.get();
        options.idle_timeout_ms = 130000;
        stream->callback_owner = stream;
        if (brpc::StreamCreate(&stream->id, controller, &options) != 0)
        {
            stream->callback_owner.reset();
            ReplyError(response, 502, rpc.request_id(), ErrorCode::AI_DEPENDENCY_FAILED);
            return;
        }
        chat2Data::SendMessageResponse result;
        AIService_Stub(channel.get()).SendMessage(&controller, &rpc, &result, nullptr);
        if (!CheckAI(response, rpc.request_id(), controller, result))
        {
            brpc::StreamClose(stream->id);
            return;
        }

        // HTTP 响应结束或用户停止生成时关闭上游流，回调负责释放最后一份引用。
        response.set_header("Cache-Control", "no-cache");
        response.set_header("X-Accel-Buffering", "no");
        response.set_chunked_content_provider("text/event-stream; charset=utf-8",
            [stream](size_t, httplib::DataSink &sink) { return stream->Write(sink); },
            [stream](bool) { brpc::StreamClose(stream->id); });
    }
}

#include "fileDependencies.hpp"

#include "BreezeFDFS.hpp"
#include "BreezeLog.hpp"
#include "BreezeRPC.hpp"
#include "dbService.pb.h"
#include "aiService.pb.h"
#include "errorHandler.hpp"
#include "utils.hpp"

#include <brpc/controller.h>
#include <cerrno>
#include <utility>

namespace chat2data
{
    namespace
    {
        using Breezefdfs::FDFSClient;

        // 删除原件时先定位 Storage，定位失败返回错误，删除返回原件已不存在时按完成处理。
        bool RemoveOriginal(const std::string &fdfs_id)
        {
            if (!chat2data::Utils::IsCompleteFastDfsId(fdfs_id))
                return false;
            // Tracker 的定位接口分别接收组名和远端路径，删除接口接收完整 ID。
            const auto slash = fdfs_id.find('/');
            const auto group = fdfs_id.substr(0, slash);
            auto *tracker = tracker_get_connection();
            if (!tracker)
                return false;

            // 先定位 Storage，Tracker 的查找错误与原件不存在分别处理。
            ConnectionInfo storage{};
            const int lookup = tracker_query_storage_update(tracker, &storage, group.c_str(), fdfs_id.c_str() + slash + 1);
            tracker_close_connection(tracker); // 关闭 Tracker 连接
            if (lookup != 0)
            {
                WRN("定位 FastDFS 原件所在节点失败，SDK 错误码 {}", lookup);
                return false;
            }
            storage.sock = -1;
            // 由 SDK 连接已定位的 Storage 并请求删除。ENOENT 表示本次重试可继续后续清理。
            const int result = storage_delete_file1(nullptr, &storage, fdfs_id.c_str());
            if (result == 0 || result == ENOENT)
                return true;

            WRN("删除 FastDFS 原件失败，SDK 错误码 {}", result);
            return false;
        }

        // 文件服务通过此适配器调用 Excel 解析和数据库服务
        class RpcFileDownstream final : public FileDownstream
        {
        public:
            RpcFileDownstream(std::shared_ptr<SvcChannels> channels, std::string excel_service, std::string db_service, std::string ai_service)
                : _channels(std::move(channels)), _excel_service(std::move(excel_service)), _db_service(std::move(db_service)), _ai_service(std::move(ai_service))
            {
            }

            std::vector<chat2Data::WorksheetData> ParseWorkbook(const std::string &request_id, const std::string &fdfs_id) override
            {
                const auto channel = _channels->getNode(_excel_service);
                if (!channel)
                    throw chat2data::Chat2DataException(chat2data::ErrorCode::FILE_DEPENDENCY_FAILED);

                // 第一步取原工作表名及顺序。每次 RPC 先判断传输结果，再检查业务错误码。
                chat2Data::ExcelParserService_Stub stub(channel.get());
                chat2Data::GetWorksheetsRequest list;
                list.set_request_id(request_id);
                list.set_fdfs_file_id(fdfs_id);
                chat2Data::GetWorksheetsResponse names;
                brpc::Controller list_controller;
                stub.GetWorksheets(&list_controller, &list, &names, nullptr);
                CheckParserResponse(list_controller, names.error_code(), request_id, names.request_id());
                if (names.worksheets().empty())
                    throw chat2data::Chat2DataException(chat2data::ErrorCode::FILE_PARSE_FAILED);

                // 第二步使用第一次 RPC 返回的名单，解析每个工作表的内容。
                chat2Data::ParseExcelRequest parse;
                parse.set_request_id(request_id);
                parse.set_fdfs_file_id(fdfs_id);
                parse.mutable_worksheets()->Swap(names.mutable_worksheets());
                chat2Data::ParseExcelResponse data;
                brpc::Controller parse_controller;
                stub.ParseExcel(&parse_controller, &parse, &data, nullptr);
                CheckParserResponse(parse_controller, data.error_code(), request_id, data.request_id());
                if (data.worksheets_size() != parse.worksheets_size())
                    throw chat2data::Chat2DataException(chat2data::ErrorCode::FILE_PARSE_FAILED);

                // 第三步按解析顺序返回工作表数据，原名与第一次 RPC 返回的名单一致。
                std::vector<chat2Data::WorksheetData> sheets;
                sheets.reserve(data.worksheets_size());
                for (int i = 0; i < data.worksheets_size(); ++i)
                {
                    if (data.worksheets(i).name() != parse.worksheets(i))
                        throw chat2data::Chat2DataException(chat2data::ErrorCode::FILE_PARSE_FAILED);
                    sheets.emplace_back().Swap(data.mutable_worksheets(i));
                }
                return sheets;
            }

            std::vector<WorksheetMapping> ImportExcelData(const FileRequestContext &context, const FileInfoEntity &file, const std::vector<chat2Data::WorksheetData> &sheets, bool &import_started) override
            {
                // 1. 获取channel连接并设置请求的跨服务日志、会话和用户信息，以及文件 ID
                const auto channel = DatabaseChannel();
                chat2Data::ImportExcelDataRequest request;
                SetDatabaseScope(request, context, file);
                request.set_fdfs_file_id(*file.fdfsFileId);
                for (const auto &sheet : sheets)
                    *request.add_worksheets() = sheet;
                chat2Data::ImportExcelDataResponse response;

                // 发出整批导入前记录批次可能已开始，超时后由文件业务继续清理。
                import_started = true;
                // 2. 调用数据库 RPC 并检查请求和响应的跨服务日志
                const auto code = CallDatabase(*channel, request, response, &chat2Data::DatabaseService_Stub::ImportExcelData, "ImportExcelData");
                if (code != ErrorCode::SUCCESS)
                    throw Chat2DataException(ErrorCode::FILE_DEPENDENCY_FAILED);

                // 保留工作簿顺序，由文件业务核对映射后一起提交就绪状态。
                std::vector<WorksheetMapping> mappings;
                mappings.reserve(response.result().worksheets_size());
                // 3. 处理调用结果
                for (const auto &sheet : response.result().worksheets())
                    mappings.push_back({sheet.worksheet_name(), sheet.table_name()});
                return mappings;
            }

            void DropTableExcel(const FileRequestContext &context, const FileInfoEntity &file) override
            {
                // 1. 获取channel连接并设置请求的跨服务日志、会话和用户信息，以及文件 ID
                const auto channel = DatabaseChannel();
                chat2Data::DropTableExcelRequest request;
                SetDatabaseScope(request, context, file);
                // 同一业务文件可以重传，通过原件 ID 定位本次待清理的批次。
                request.set_fdfs_file_id(*file.fdfsFileId);
                chat2Data::DropTableExcelResponse response;
                // 2. 调用数据库子服务中的 DropTableExcel RPC 并检查请求和响应的跨服务日志
                const auto code = CallDatabase(*channel, request, response, &chat2Data::DatabaseService_Stub::DropTableExcel, "DropTableExcel");
                if (code == ErrorCode::DB_IMPORT_BUSY)
                    throw Chat2DataException(ErrorCode::FILE_BUSY);
                if (code != ErrorCode::SUCCESS)
                    throw Chat2DataException(ErrorCode::FILE_DEPENDENCY_FAILED);
            }

            chat2Data::FilePreviewSheet PreviewImportedWorksheet(const FileRequestContext &context, const FileInfoEntity &file, const std::string &table_name, int page, int page_size) override
            {
                // 1. 获取channel连接并设置请求的跨服务日志、会话和用户信息，以及文件 ID
                const auto channel = DatabaseChannel();
                chat2Data::GetTableDataRequest request;
                SetDatabaseScope(request, context, file);
                // 文件预览使用内部 Excel 连接读取已导入的原表
                request.set_connection_id("excel_default");
                request.set_table_name(table_name);
                request.set_force_original(true);
                request.set_page_number(page);
                request.set_page_size(page_size);
                chat2Data::GetTableDataResponse response;
                // 2. 通过数据库子服务获取指定表的分页数据
                const auto code = CallDatabase(*channel, request, response, &chat2Data::DatabaseService_Stub::GetTableData, "GetTableData");
                if (code == ErrorCode::DB_INVALID_INPUT)
                    throw Chat2DataException(ErrorCode::FILE_INVALID_INPUT);
                if (code == ErrorCode::DB_RESULT_LIMIT)
                    throw Chat2DataException(ErrorCode::FILE_PREVIEW_TOO_LARGE);
                if (code != ErrorCode::SUCCESS)
                    throw Chat2DataException(ErrorCode::FILE_DEPENDENCY_FAILED);
                // 3. 处理请求结果
                // 数据库已按原始行列顺序返回用户数据，文件业务补充工作表名和分页信息
                chat2Data::FilePreviewSheet sheet;
                auto *result = response.mutable_result();
                for (const auto &column : result->table_schema().column_info())
                    sheet.add_columns(column.name());
                auto *data = result->mutable_table_data();
                sheet.set_total_rows(data->total_rows());
                for (auto &row : *data->mutable_rows())
                    sheet.add_data()->mutable_cells()->Swap(row.mutable_cells());
                return sheet;
            }

            bool HasSQLiteFileConnections(const FileInfoEntity &file) override
            {
                const auto channel = _channels->getNode(_db_service);
                if (!channel)
                    throw Chat2DataException(ErrorCode::FILE_DEPENDENCY_FAILED);

                // 文件已标记为删除中。收到成功响应后，再根据占用状态决定是否删除原件。
                chat2Data::IsSQLiteFileInUseRequest request;
                request.set_request_id(Utils::GenerateUUID());
                request.set_file_id(file.fileId);
                chat2Data::IsSQLiteFileInUseResponse response;
                brpc::Controller controller;
                // 这里调用数据库子服务新增rpc接口查询 SQLite 文件是否有正在建立、已建立或正在清理的连接
                chat2Data::DatabaseService_Stub(channel.get()).IsSQLiteFileInUse(&controller, &request, &response, nullptr);
                if (controller.Failed() || response.request_id() != request.request_id() || response.error_code() != 0 || !response.has_result())
                {
                    WRN("查询 SQLite 文件占用失败，请求 ID {}，文件 ID {}，RPC 错误码 {}，下游错误码 {}", request.request_id(), file.fileId, controller.ErrorCode(), response.error_code());
                    throw Chat2DataException(ErrorCode::FILE_DEPENDENCY_FAILED);
                }
                return response.result().in_use();
            }

            // 文件归属由本服务核对，AI 在自己的事务内检查会话和文件状态。
            void UpdateSessionFile(const FileInfoEntity &file, const std::string &chat_id) override
            {
                chat2Data::UpdateSessionFileRequest request;
                request.set_chat_session_id(chat_id);
                CallAI(file, request, &chat2Data::AIService_Stub::UpdateSessionFile);
            }

            // 先清理该文件关联的全部会话，成功后文件业务再清理导入表和原件。
            void DeleteFileChatSessions(const FileInfoEntity &file) override
            {
                chat2Data::DeleteFileChatSessionsRequest request;
                CallAI(file, request, &chat2Data::AIService_Stub::DeleteFileChatSessions);
            }

        private:
            template <typename Request, typename Response>
            void CallAI(const FileInfoEntity &file, Request &request, void (chat2Data::AIService_Stub::*method)(google::protobuf::RpcController *, const Request *, Response *, google::protobuf::Closure *))
            {
                auto channel = _channels->getNode(_ai_service);
                if (!channel)
                    throw Chat2DataException(ErrorCode::FILE_DEPENDENCY_FAILED);
                request.set_request_id(Utils::GenerateUUID());
                request.set_user_id(file.userId);
                request.set_file_id(file.fileId);
                brpc::Controller controller;
                controller.set_max_retry(0);
                Response response;
                chat2Data::AIService_Stub stub(channel.get());
                (stub.*method)(&controller, &request, &response, nullptr);
                if (controller.Failed() || response.request_id() != request.request_id())
                {
                    WRN("调用 AI 会话服务失败，请求 ID {}，文件 ID {}，RPC 错误码 {}", request.request_id(), file.fileId, controller.ErrorCode());
                    throw Chat2DataException(ErrorCode::FILE_DEPENDENCY_FAILED);
                }
                if (response.error_code() == static_cast<int>(ErrorCode::AI_SESSION_BUSY))
                    throw Chat2DataException(ErrorCode::FILE_BUSY);
                if (response.error_code())
                    throw Chat2DataException(static_cast<ErrorCode>(response.error_code()));
            }

            // 获取数据库服务的已发现节点
            std::shared_ptr<brpc::Channel> DatabaseChannel() const
            {
                auto channel = _channels->getNode(_db_service);
                if (!channel)
                    throw Chat2DataException(ErrorCode::FILE_DEPENDENCY_FAILED);
                return channel;
            }

            // 设置数据库 RPC 请求的跨服务日志、会话和用户信息，以及文件 ID。
            template <typename Request>
            static void SetDatabaseScope(Request &request, const FileRequestContext &context, const FileInfoEntity &file)
            {
                request.set_request_id(context.request_id);
                request.set_session_id(context.session_id);
                request.set_user_id(context.user_id);
                request.set_file_id(file.fileId);
            }

            // 调用数据库 RPC 并检查请求和响应的跨服务日志，返回下游业务错误码。
            template <typename Request, typename Response, typename Method>
            static ErrorCode CallDatabase(brpc::Channel &channel, const Request &request, Response &response, Method method, const char *operation)
            {
                brpc::Controller controller;
                // 上传和清理的重试由文件业务安排，每次调用只发出一次请求
                controller.set_max_retry(0);
                chat2Data::DatabaseService_Stub stub(&channel);
                // 调用数据库子服务的指定 RPC 方法
                (stub.*method)(&controller, &request, &response, nullptr);
                if (controller.Failed() || response.request_id() != request.request_id())
                {
                    WRN("调用数据库 RPC {} 失败，请求 ID {}，文件 ID {}，RPC 错误码 {}", operation, request.request_id(), request.file_id(), controller.ErrorCode());
                    throw Chat2DataException(ErrorCode::FILE_DEPENDENCY_FAILED);
                }

                const auto code = static_cast<ErrorCode>(response.error_code());
                if (code != ErrorCode::SUCCESS)
                {
                    WRN("数据库 RPC {} 返回业务错误，请求 ID {}，文件 ID {}，下游错误码 {}", operation, request.request_id(), request.file_id(), response.error_code());
                }
                return code;
            }

            static void CheckParserResponse(const brpc::Controller &controller, int error_code, const std::string &request_id, const std::string &response_request_id)
            {
                if (controller.Failed())
                {
                    WRN("调用 Excel 解析服务失败，请求 ID {}，RPC 错误码 {}", request_id, controller.ErrorCode());
                    throw chat2data::Chat2DataException(chat2data::ErrorCode::FILE_DEPENDENCY_FAILED);
                }
                // 先确认返回内容属于本次请求，再检查下游业务是否成功。
                if (response_request_id != request_id)
                {
                    WRN("Excel 解析响应请求 ID 校验失败，请求 ID {}", request_id);
                    throw chat2data::Chat2DataException(chat2data::ErrorCode::FILE_DEPENDENCY_FAILED);
                }
                if (error_code != 0)
                {
                    WRN("Excel 解析失败，请求 ID {}，下游错误码 {}", request_id, error_code);
                    throw chat2data::Chat2DataException(chat2data::ErrorCode::FILE_PARSE_FAILED);
                }
            }

            std::shared_ptr<SvcChannels> _channels;
            std::string _excel_service;
            std::string _db_service;
            std::string _ai_service;
        };
    }

    FileStorage MakeFastDfsStorage()
    {
        // 上传和下载复用 BreezeFDFS，删除单独保留 SDK 错误码以支持重试。
        return {FDFSClient::upload_from_buff, FDFSClient::download_to_buff, RemoveOriginal};
    }

    std::unique_ptr<FileDownstream> MakeFileDownstream(std::shared_ptr<SvcChannels> channels, std::string excel_service, std::string db_service, std::string ai_service)
    {
        return std::make_unique<RpcFileDownstream>(std::move(channels), std::move(excel_service), std::move(db_service), std::move(ai_service));
    }
}

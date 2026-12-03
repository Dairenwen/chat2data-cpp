#include "fileDependencies.hpp"

#include "BreezeFDFS.hpp"
#include "BreezeLog.hpp"
#include "BreezeRPC.hpp"
#include "dbService.pb.h"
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

        // 文件服务的内部适配器，负责调用 Excel 解析和 SQLite 占用查询
        class RpcFileDownstream final : public FileDownstream
        {
        public:
            RpcFileDownstream(std::shared_ptr<SvcChannels> channels, std::string excel_service, std::string db_service)
                : _channels(std::move(channels)), _excel_service(std::move(excel_service)), _db_service(std::move(db_service))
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

            // Excel 入库、预览、清表及 AI 依赖保留占位实现。
            std::vector<WorksheetMapping> ImportExcelData(const FileInfoEntity &, const std::vector<chat2Data::WorksheetData> &, bool &) override { throw chat2data::Chat2DataException(chat2data::ErrorCode::FILE_DEPENDENCY_FAILED); }
            void DropTableExcel(const FileInfoEntity &) override { throw chat2data::Chat2DataException(chat2data::ErrorCode::FILE_DEPENDENCY_FAILED); }
            chat2Data::FilePreviewSheet PreviewImportedWorksheet(const FileInfoEntity &, const std::string &, int, int) override { throw chat2data::Chat2DataException(chat2data::ErrorCode::FILE_DEPENDENCY_FAILED); }
            void UpdateSessionFile(const FileInfoEntity &, const std::string &) override { throw chat2data::Chat2DataException(chat2data::ErrorCode::FILE_DEPENDENCY_FAILED); }
            void DeleteFileChatSessions(const FileInfoEntity &) override { throw chat2data::Chat2DataException(chat2data::ErrorCode::FILE_DEPENDENCY_FAILED); }

        private:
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
        };
    }

    FileStorage MakeFastDfsStorage()
    {
        // 上传和下载复用 BreezeFDFS，删除单独保留 SDK 错误码以支持重试。
        return {FDFSClient::upload_from_buff, FDFSClient::download_to_buff, RemoveOriginal};
    }

    std::unique_ptr<FileDownstream> MakeFileDownstream(std::shared_ptr<SvcChannels> channels, std::string excel_service, std::string db_service)
    {
        return std::make_unique<RpcFileDownstream>(std::move(channels), std::move(excel_service), std::move(db_service));
    }
}

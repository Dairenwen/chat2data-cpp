#pragma once

#include "excelParseService.pb.h"
#include "fileData.hpp"
#include "fileService.pb.h"

#include <functional>
#include <string_view>

class SvcChannels;

namespace chat2data
{
    // FastDFS 原件操作由服务进程提供，测试可以注入同样的上传、下载和删除接口。
    struct FileStorage
    {
        // 接收原件字节，成功时返回组名和远端路径组成的完整 FastDFS ID。
        std::function<std::optional<std::string>(const std::string &)> upload;
        // 按完整 FastDFS ID 下载原件，把二进制内容写入第二个参数。
        std::function<bool(const std::string &, std::string &)> download;
        // 原件删除成功或 Storage 确认原件已不存在时返回 true。
        std::function<bool(const std::string &)> remove;
    };

    // 文件 RPC 向数据库子服务传递的请求标识和已鉴权身份
    struct FileRequestContext
    {
        std::string request_id; // 关联当前请求的跨服务日志
        std::string session_id; // 调用方已校验的登录会话 ID
        std::string user_id;    // 调用方鉴权得到的用户 ID
    };

    /**
     * @brief 文件业务调用下游能力的内部 C++ 接口。
     * @note 生产适配器通过 RPC 访问 Excel 解析、数据库和 AI 服务。
     */
    class FileDownstream
    {
    public:
        virtual ~FileDownstream() = default;

        /**
         * @brief 从解析子服务取得按工作簿顺序排列的数据。
         * @param fdfs_id Excel 原件的完整 FastDFS 文件 ID。
         * @note 先用 GetWorksheets 取得名称，再按该顺序调用 ParseExcel。
         */
        virtual std::vector<chat2Data::WorksheetData> ParseWorkbook(const std::string &request_id, const std::string &fdfs_id) = 0;

        // 按工作簿顺序导入并返回映射。发出 RPC 前设置 import_started，供文件业务在失败后清理批次。
        virtual std::vector<WorksheetMapping> ImportExcelData(const FileRequestContext &context, const FileInfoEntity &file, const std::vector<chat2Data::WorksheetData> &sheets, bool &import_started) = 0;

        // 按文件和原件批次清理动态表。导入仍在执行时报告 FILE_BUSY，调用方保留资源定位信息。
        virtual void DropTableExcel(const FileRequestContext &context, const FileInfoEntity &file) = 0;

        /**
         * @brief 通过实际表名读取指定数据页。
         * @return 按导入顺序排列的列名、数据和总行数，总行数只统计数据行。
         * @note 通过 GetTableData 读取已入库的原表，分页信息由文件业务组装。
         */
        virtual chat2Data::FilePreviewSheet PreviewImportedWorksheet(const FileRequestContext &context, const FileInfoEntity &file, const std::string &table_name, int page, int page_size) = 0;

        /**
         * @brief 查询 SQLite 文件是否有正在建立、已建立或正在清理的连接。
         * @note 通过 IsSQLiteFileInUse 查询当前单个数据库服务节点，查询失败时报告 FILE_DEPENDENCY_FAILED。
         */
        virtual bool HasSQLiteFileConnections(const FileInfoEntity &file) = 0;

        /**
         * @brief 由 AI 子服务在校验会话归属后保存文件关联。
         */
        virtual void UpdateSessionFile(const FileInfoEntity &file, const std::string &chat_session_id) = 0;

        /**
         * @brief 由 AI 子服务清理引用该文件的会话及其消息。
         */
        virtual void DeleteFileChatSessions(const FileInfoEntity &file) = 0;
    };

    FileStorage MakeFastDfsStorage();
    // 通过已发现的节点调用 Excel 解析和数据库 RPC
    std::unique_ptr<FileDownstream> MakeFileDownstream(std::shared_ptr<SvcChannels> channels, std::string excel_service, std::string db_service, std::string ai_service = "aiService");
}

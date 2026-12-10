#pragma once

#include <cstdint>
#include <string>

#include <odb/core.hxx>
#include <odb/nullable.hxx>

namespace chat2data
{
        // 业务会话保留资源关联和处理状态。消息及会话时间由 ModelBridge 保存
#pragma db object table("tbl_chatSession") options("DEFAULT CHARACTER SET utf8mb4")
        class ChatSessionEntity
        {
        public:
#pragma db id auto type("BIGINT UNSIGNED")
                std::uint64_t id = 0; // MySQL 行主键。

#pragma db column("chatSessionId") unique not_null type("VARCHAR(128)")
                std::string chatSessionId; // ModelBridge 会话 ID。

#pragma db column("userId") not_null type("VARCHAR(32)")
                std::string userId; // 网关鉴权确认的业务用户。

#pragma db column("sessionType") not_null type("VARCHAR(20)")
                std::string sessionType; // excel、db 或 plain。

#pragma db column("modelName") not_null type("VARCHAR(255)")
                std::string modelName; // 创建会话时的模型展示名称。

#pragma db column("fileId") null type("VARCHAR(32)")
                odb::nullable<std::string> fileId; // Excel 会话关联的业务文件 ID。

#pragma db column("dbConnectionInfo") null type("TEXT")
                odb::nullable<std::string> dbConnectionInfo; // 已核实的表名，用于历史展示。

#pragma db not_null type("VARCHAR(16)")
                std::string status; // creating、ready 或 deleting。

#pragma db index("chat_session_owner_status") members(userId, status)
#pragma db index("chat_session_owner_file") members(userId, fileId)
        };
}

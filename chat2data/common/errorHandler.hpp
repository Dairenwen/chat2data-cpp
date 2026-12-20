#pragma once

#include <exception>
#include <string>

namespace chat2data
{
    enum class ErrorCode
    {
        SUCCESS = 0,

        // 用户子服务：100～199。
        USER_CACHE_INVALID = 100, // 缓存数据无法解析或字段不完整。
        USER_INVALID_INPUT,
        USER_NICKNAME_TAKEN,
        USER_EMAIL_TAKEN,
        USER_REGISTER_CONFLICT,
        USER_INVALID_LOGIN,
        USER_NOT_FOUND,
        USER_SESSION_NOT_FOUND,
        USER_SESSION_EXPIRED,
        USER_CODE_MISMATCH,
        USER_CODE_MISSING,
        USER_NOTIFICATION_FAILED,
        USER_CREDENTIAL_FAILURE,
        USER_BUSINESS_FAILED,
        USER_SERVER_CONFIG_INVALID,
        USER_ETCD_CONNECTION_FAILED,
        USER_SERVER_START_FAILED,
        USER_SERVICE_DISCOVERY_FAILED,
        USER_SERVICE_REGISTRATION_FAILED,
        // 文件子服务：200～299。
        FILE_INVALID_INPUT = 200,
        FILE_UNAVAILABLE,
        FILE_BUSY,
        FILE_ALREADY_UPLOADED,
        FILE_UPLOAD_EXPIRED,
        FILE_STORAGE_FAILED,
        FILE_PARSE_FAILED,
        FILE_DEPENDENCY_FAILED,
        FILE_SQLITE_IN_USE,
        FILE_PREVIEW_TOO_LARGE,
        FILE_CACHE_FAILED,
        FILE_BUSINESS_FAILED,
        FILE_SERVER_CONFIG_INVALID,
        FILE_ETCD_CONNECTION_FAILED,
        FILE_SERVER_START_FAILED,
        FILE_SERVICE_DISCOVERY_FAILED,
        FILE_SERVICE_REGISTRATION_FAILED,
        // 数据库子服务：300～399。
        DB_INVALID_INPUT = 300,
        DB_CONNECTION_UNAVAILABLE,
        DB_CONNECTION_FAILED,
        DB_FILE_UNAVAILABLE,
        DB_SQLITE_DOWNLOAD_FAILED,
        DB_QUERY_FAILED,
        DB_SQL_REJECTED,
        DB_SQL_FAILED,
        DB_RESULT_LIMIT,
        DB_TIMEOUT,
        DB_READONLY,
        DB_BACKUP_FAILED,
        DB_IMPORT_FAILED,
        DB_IMPORT_BUSY,
        DB_IMPORT_SEALED,
        DB_CLEANUP_FAILED,
        DB_DEPENDENCY_FAILED,
        DB_BUSINESS_FAILED,
        DB_SERVER_CONFIG_INVALID,
        DB_ETCD_CONNECTION_FAILED,
        DB_SERVER_START_FAILED,
        DB_SERVICE_DISCOVERY_FAILED,
        DB_SERVICE_REGISTRATION_FAILED,
        // Excel 解析子服务：400～499。
        EXCEL_INVALID_INPUT = 400,
        EXCEL_DOWNLOAD_FAILED,
        EXCEL_WORKBOOK_INVALID,
        EXCEL_WORKSHEET_NOT_FOUND,
        EXCEL_EMPTY_WORKSHEET,
        EXCEL_PARSE_FAILED,
        EXCEL_SERVER_CONFIG_INVALID,
        EXCEL_ETCD_CONNECTION_FAILED,
        EXCEL_SERVER_START_FAILED,
        EXCEL_SERVICE_REGISTRATION_FAILED,
        // 通知子服务：500～599。
        NOTIFY_INVALID_INPUT = 500,
        NOTIFY_SEND_FAILED,
        NOTIFY_SEND_TIMEOUT,
        NOTIFY_BUSINESS_FAILED,
        NOTIFY_SERVER_CONFIG_INVALID,
        NOTIFY_TEMPLATE_UNREADABLE,
        NOTIFY_ETCD_CONNECTION_FAILED,
        NOTIFY_SERVER_START_FAILED,
        NOTIFY_SERVICE_REGISTRATION_FAILED,
        // AI 子服务：600～699。
        AI_INVALID_INPUT = 600,
        AI_SESSION_UNAVAILABLE,
        AI_SESSION_BUSY,
        AI_MODEL_UNAVAILABLE,
        AI_DATA_UNAVAILABLE,
        AI_QUERY_REJECTED,
        AI_MODEL_FAILED,
        AI_DEPENDENCY_FAILED,
        AI_PERSISTENCE_FAILED,
        AI_WRITE_RESULT_UNKNOWN,
        // 网关子服务：700～799。
        GATEWAY_USER_RPC_FAILED = 700,
        GATEWAY_NOT_IMPLEMENTED,
        GATEWAY_FILE_RPC_FAILED,
        GATEWAY_DB_RPC_FAILED,
    };

    // 返回错误码对应的描述；未定义的错误码返回“未知错误”。
    std::string error2String(ErrorCode error_code);

    // 根据错误码所属范围返回子服务名称；范围外返回“未知服务”。
    std::string getServiceName(ErrorCode error_code);

    // 业务错误保留原错误码，附加说明只使用固定文案。
    enum class ErrorDetail
    {
        ForeignKey,
        Duplicate,
        Required,
        Check,
        Parent,
        Hidden,
        MySQLForeign,
        Sequence,
        Permission,
        Layout,
        None
    };
    ErrorDetail knownDetail(const std::string &description);

    class Chat2DataException : public std::exception
    {
    public:
        explicit Chat2DataException(ErrorCode error_code, ErrorDetail detail = ErrorDetail::None);
        const std::string &Description() const noexcept { return _error_description; }
        const char *what() const noexcept override;
        ErrorCode Code() const noexcept;

    private:
        ErrorCode _error_code;
        std::string _error_description;
        std::string _message;
    };
}

#include "errorHandler.hpp"

#include <unordered_map>

namespace chat2data
{
    std::string error2String(ErrorCode error_code)
    {
        static const std::unordered_map<ErrorCode, std::string> descriptions = {
            {ErrorCode::SUCCESS, "操作成功"},
            // 用户子服务错误描述。
            {ErrorCode::USER_CACHE_INVALID, "用户缓存数据无效"},
            {ErrorCode::USER_INVALID_INPUT, "用户请求参数无效"},
            {ErrorCode::USER_NICKNAME_TAKEN, "昵称已被使用"},
            {ErrorCode::USER_EMAIL_TAKEN, "邮箱已被使用"},
            {ErrorCode::USER_REGISTER_CONFLICT, "注册信息与已有记录冲突"},
            {ErrorCode::USER_INVALID_LOGIN, "账号或密码错误"},
            {ErrorCode::USER_NOT_FOUND, "用户不存在"},
            {ErrorCode::USER_SESSION_NOT_FOUND, "会话不存在"},
            {ErrorCode::USER_SESSION_EXPIRED, "会话已过期"},
            {ErrorCode::USER_CODE_MISMATCH, "验证码不匹配"},
            {ErrorCode::USER_CODE_MISSING, "验证码不存在或已过期"},
            {ErrorCode::USER_NOTIFICATION_FAILED, "验证码邮件发送失败"},
            {ErrorCode::USER_CREDENTIAL_FAILURE, "安全凭证处理失败"},
            {ErrorCode::USER_BUSINESS_FAILED, "用户业务处理失败"},
            {ErrorCode::USER_SERVER_CONFIG_INVALID, "用户服务启动配置无效"},
            {ErrorCode::USER_ETCD_CONNECTION_FAILED, "无法连接用户服务的 etcd 端点"},
            {ErrorCode::USER_SERVER_START_FAILED, "用户服务启动失败"},
            {ErrorCode::USER_SERVICE_DISCOVERY_FAILED, "用户服务发现启动失败"},
            {ErrorCode::USER_SERVICE_REGISTRATION_FAILED, "用户服务注册失败"},
            // 文件子服务错误描述。
            {ErrorCode::FILE_INVALID_INPUT, "文件请求参数无效"},
            {ErrorCode::FILE_UNAVAILABLE, "文件不可用"},
            {ErrorCode::FILE_BUSY, "文件处理中，请稍后重试"},
            {ErrorCode::FILE_ALREADY_UPLOADED, "文件已上传"},
            {ErrorCode::FILE_UPLOAD_EXPIRED, "文件上传登记已过期，请重新登记"},
            {ErrorCode::FILE_STORAGE_FAILED, "访问 FastDFS 失败"},
            {ErrorCode::FILE_PARSE_FAILED, "解析 Excel 文件失败"},
            {ErrorCode::FILE_DEPENDENCY_FAILED, "文件处理所需的下游服务不可用或调用失败"},
            {ErrorCode::FILE_SQLITE_IN_USE, "请先断开 SQLite 连接再删除文件"},
            {ErrorCode::FILE_PREVIEW_TOO_LARGE, "预览数据量过大，请指定工作表或减小页容量"},
            {ErrorCode::FILE_CACHE_FAILED, "文件缓存操作失败"},
            {ErrorCode::FILE_BUSINESS_FAILED, "文件业务处理失败"},
            {ErrorCode::FILE_SERVER_CONFIG_INVALID, "文件服务启动配置无效"},
            {ErrorCode::FILE_ETCD_CONNECTION_FAILED, "无法连接文件服务的 etcd 端点"},
            {ErrorCode::FILE_SERVER_START_FAILED, "文件服务启动失败"},
            {ErrorCode::FILE_SERVICE_DISCOVERY_FAILED, "文件服务发现启动失败"},
            {ErrorCode::FILE_SERVICE_REGISTRATION_FAILED, "文件服务注册失败"},
            // 数据库子服务错误描述。
            {ErrorCode::DB_INVALID_INPUT, "数据库请求参数无效"},
            {ErrorCode::DB_CONNECTION_UNAVAILABLE, "数据库连接不可用"},
            {ErrorCode::DB_CONNECTION_FAILED, "建立数据库连接失败"},
            {ErrorCode::DB_FILE_UNAVAILABLE, "文件或工作表不可用"},
            {ErrorCode::DB_SQLITE_DOWNLOAD_FAILED, "下载 SQLite 原件失败"},
            {ErrorCode::DB_QUERY_FAILED, "读取数据库数据失败"},
            {ErrorCode::DB_SQL_REJECTED, "SQL 超出支持或授权范围"},
            {ErrorCode::DB_SQL_FAILED, "执行 SQL 失败"},
            {ErrorCode::DB_RESULT_LIMIT, "数据库结果超过限制"},
            {ErrorCode::DB_TIMEOUT, "数据库操作超时"},
            {ErrorCode::DB_READONLY, "SQLite 连接处于只读模式"},
            {ErrorCode::DB_BACKUP_FAILED, "准备或释放工作副本失败"},
            {ErrorCode::DB_IMPORT_FAILED, "Excel 导入失败"},
            {ErrorCode::DB_IMPORT_BUSY, "Excel 批次处理中，请稍后重试"},
            {ErrorCode::DB_IMPORT_SEALED, "Excel 批次已经封存"},
            {ErrorCode::DB_CLEANUP_FAILED, "数据库资源待清理"},
            {ErrorCode::DB_DEPENDENCY_FAILED, "数据库下游服务调用失败"},
            {ErrorCode::DB_BUSINESS_FAILED, "数据库业务处理失败"},
            {ErrorCode::DB_SERVER_CONFIG_INVALID, "数据库服务启动配置无效"},
            {ErrorCode::DB_ETCD_CONNECTION_FAILED, "无法连接数据库服务的 etcd 端点"},
            {ErrorCode::DB_SERVER_START_FAILED, "数据库服务启动失败"},
            {ErrorCode::DB_SERVICE_DISCOVERY_FAILED, "数据库服务发现启动失败"},
            {ErrorCode::DB_SERVICE_REGISTRATION_FAILED, "数据库服务注册失败"},
            // Excel 解析子服务错误描述。
            {ErrorCode::EXCEL_INVALID_INPUT, "Excel 解析请求参数无效"},
            {ErrorCode::EXCEL_DOWNLOAD_FAILED, "下载 Excel 工作簿失败"},
            {ErrorCode::EXCEL_WORKBOOK_INVALID, "Excel 工作簿无效"},
            {ErrorCode::EXCEL_WORKSHEET_NOT_FOUND, "Excel 工作表不存在"},
            {ErrorCode::EXCEL_EMPTY_WORKSHEET, "Excel 工作表没有可解析的数据结构"},
            {ErrorCode::EXCEL_PARSE_FAILED, "解析 Excel 工作表失败"},
            {ErrorCode::EXCEL_SERVER_CONFIG_INVALID, "Excel 解析服务启动配置无效"},
            {ErrorCode::EXCEL_ETCD_CONNECTION_FAILED, "无法连接 Excel 解析服务的 etcd 端点"},
            {ErrorCode::EXCEL_SERVER_START_FAILED, "Excel 解析服务启动失败"},
            {ErrorCode::EXCEL_SERVICE_REGISTRATION_FAILED, "Excel 解析服务注册失败"},
            // 通知子服务错误描述。
            {ErrorCode::NOTIFY_INVALID_INPUT, "通知请求参数无效"},
            {ErrorCode::NOTIFY_SEND_FAILED, "邮件发送失败"},
            {ErrorCode::NOTIFY_SEND_TIMEOUT, "等待邮件发送结果超时"},
            {ErrorCode::NOTIFY_BUSINESS_FAILED, "通知业务处理失败"},
            {ErrorCode::NOTIFY_SERVER_CONFIG_INVALID, "通知服务启动配置无效"},
            {ErrorCode::NOTIFY_TEMPLATE_UNREADABLE, "无法读取验证码邮件模板"},
            {ErrorCode::NOTIFY_ETCD_CONNECTION_FAILED, "无法连接通知服务的 etcd 端点"},
            {ErrorCode::NOTIFY_SERVER_START_FAILED, "通知服务启动失败"},
            {ErrorCode::NOTIFY_SERVICE_REGISTRATION_FAILED, "通知服务注册失败"},
            // AI 子服务错误描述。
            {ErrorCode::AI_INVALID_INPUT, "AI 请求参数无效"},
            {ErrorCode::AI_SESSION_UNAVAILABLE, "聊天会话不可用"},
            {ErrorCode::AI_SESSION_BUSY, "聊天会话正在处理，请稍后重试"},
            {ErrorCode::AI_MODEL_UNAVAILABLE, "所选模型不可用"},
            {ErrorCode::AI_DATA_UNAVAILABLE, "文件、连接或数据表不可用"},
            {ErrorCode::AI_QUERY_REJECTED, "数据操作超出支持范围"},
            {ErrorCode::AI_MODEL_FAILED, "模型调用失败"},
            {ErrorCode::AI_DEPENDENCY_FAILED, "AI 业务所需的下游服务不可用或调用失败"},
            {ErrorCode::AI_PERSISTENCE_FAILED, "聊天会话或消息保存失败"},
            {ErrorCode::AI_WRITE_RESULT_UNKNOWN, "写入结果未知，请先查看工作副本，再决定是否重新发起操作"},
            // 网关子服务错误描述。
            {ErrorCode::GATEWAY_USER_RPC_FAILED, "网关无法调用用户服务"},
            {ErrorCode::GATEWAY_NOT_IMPLEMENTED, "后端接口暂未接通"},
            {ErrorCode::GATEWAY_FILE_RPC_FAILED, "网关无法调用文件服务"},
            {ErrorCode::GATEWAY_DB_RPC_FAILED, "网关无法调用数据库服务"},
        };

        const auto it = descriptions.find(error_code);
        return it != descriptions.end() ? it->second : "未知错误";
    }

    std::string getServiceName(ErrorCode error_code)
    {
        const int value = static_cast<int>(error_code);
        if (value < 100 || value > 799)
        {
            return "未知服务";
        }

        switch (value / 100)
        {
        case 1:
            return "userService";
        case 2:
            return "fileService";
        case 3:
            return "dbService";
        case 4:
            return "excelService";
        case 5:
            return "notifyService";
        case 6:
            return "aiService";
        case 7:
            return "gatewayService";
        }
        return "未知服务";
    }

    namespace
    {
        constexpr const char *details[] = {
            "外键校验失败。请确认关联编号在原数据库的父表中存在，其他表的工作副本不会参与校验。",
            "主键或唯一值重复。请检查新增的编号以及批次内是否有重复值。",
            "必填列缺少值。请补齐非空字段后重新生成计划。",
            "数据未通过表的 CHECK 约束。请检查数值范围和字段格式。",
            "无法为当前表建立外键依赖副本。请检查父表是否存在、引用是否循环以及关联字段是否有效。",
            "工作副本暂不支持生成列或隐藏列。请改用只含普通列的表。",
            "MySQL 临时表无法保留当前表的外键约束。请改用独立的无外键测试表。",
            "原表自增序列超出副本可恢复的范围，已停止创建副本以免复用旧编号。",
            "创建工作副本时数据库拒绝访问。请检查读取原表及创建临时表的权限。",
            "写入计划中的字段重复或各行字段顺序不一致。请按相同列顺序重新生成计划。"};
        static_assert(sizeof(details) / sizeof(*details) == static_cast<unsigned>(ErrorDetail::None));
    }

    ErrorDetail knownDetail(const std::string &description)
    {
        for (unsigned i = 0; i < static_cast<unsigned>(ErrorDetail::None); ++i)
            if (description == details[i])
                return static_cast<ErrorDetail>(i);
        return ErrorDetail::None;
    }

    Chat2DataException::Chat2DataException(ErrorCode error_code, ErrorDetail detail)
        : _error_code(error_code),
          _error_description(detail == ErrorDetail::None ? error2String(error_code) : details[static_cast<unsigned>(detail)]),
          _message(getServiceName(_error_code) + ": " + _error_description)
    {
    }

    const char *Chat2DataException::what() const noexcept
    {
        return _message.c_str();
    }

    ErrorCode Chat2DataException::Code() const noexcept
    {
        return _error_code;
    }
}

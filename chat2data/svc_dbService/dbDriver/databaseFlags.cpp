#include "databaseFlags.hpp"

#include <gflags/gflags.h>

#include <stdexcept>
#include <string_view>
#include <utility>

DEFINE_string(db_mysql_host, "dev-mysql", "MySQL 服务器地址");
DEFINE_uint32(db_mysql_port, 3306, "MySQL 服务器端口");
DEFINE_string(db_mysql_database, "chat2data", "MySQL 数据库名");
DEFINE_string(db_mysql_user, "root", "MySQL 登录账号");
DEFINE_string(db_mysql_password, "123456", "MySQL 登录密码");
DEFINE_string(db_mysql_charset, "utf8mb4", "MySQL 连接字符集");
DEFINE_uint32(db_mysql_connect_timeout_seconds, 5, "MySQL 建连超时秒数");
DEFINE_uint32(db_mysql_read_timeout_seconds, 30, "MySQL 读取超时秒数");
DEFINE_uint32(db_mysql_write_timeout_seconds, 30, "MySQL 写入超时秒数");
DEFINE_string(db_mysql_tls_mode, "preferred", "MySQL TLS 模式，支持 disabled、preferred、required、verify_ca、verify_identity");
DEFINE_string(db_mysql_tls_ca_file, "", "MySQL TLS CA 证书路径");
DEFINE_string(db_sqlite_path, "", "SQLite 数据库文件路径");
DEFINE_bool(db_sqlite_readonly, true, "以只读方式打开 SQLite 数据库");
DEFINE_int32(db_sqlite_busy_timeout_ms, 1000, "SQLite 等待文件锁的毫秒数");

namespace chat2data
{
    namespace
    {
        constexpr std::pair<std::string_view, MySQLTlsMode> kTlsModes[]{
            {"disabled", MySQLTlsMode::Disabled},
            {"preferred", MySQLTlsMode::Preferred},
            {"required", MySQLTlsMode::Required},
            {"verify_ca", MySQLTlsMode::VerifyCA},
            {"verify_identity", MySQLTlsMode::VerifyIdentity},
        };

        const MySQLTlsMode *FindTlsMode(std::string_view value)
        {
            for (const auto &[name, mode] : kTlsModes)
            {
                if (name == value)
                    return &mode;
            }
            return nullptr;
        }

        bool ValidateTlsMode(const char *, const std::string &value)
        {
            return FindTlsMode(value) != nullptr;
        }

        DEFINE_validator(db_mysql_tls_mode, ValidateTlsMode);
    }

    MySQLConfig MySQLConfigFromFlags()
    {
        // 1. 读取地址和登录信息。2. 补上编码、超时和 TLS。3. 返回一份独立设置供工厂校验。
        MySQLConfig config;
        config.host = FLAGS_db_mysql_host;
        config.port = FLAGS_db_mysql_port;
        config.database = FLAGS_db_mysql_database;
        config.username = FLAGS_db_mysql_user;
        config.password = FLAGS_db_mysql_password;
        config.charset = FLAGS_db_mysql_charset;
        config.connectTimeoutSeconds = FLAGS_db_mysql_connect_timeout_seconds;
        config.readTimeoutSeconds = FLAGS_db_mysql_read_timeout_seconds;
        config.writeTimeoutSeconds = FLAGS_db_mysql_write_timeout_seconds;
        const auto *mode = FindTlsMode(FLAGS_db_mysql_tls_mode);
        if (!mode)
            throw std::invalid_argument("MySQL TLS 模式无效");
        config.tlsMode = *mode;
        config.tlsCaFile = FLAGS_db_mysql_tls_ca_file;
        return config;
    }

    SQLiteConfig SQLiteConfigFromFlags()
    {
        // 1. 取得文件路径。2. 记录打开模式和锁等待时间。3. 由驱动在建连时应用。
        SQLiteConfig config;
        config.path = FLAGS_db_sqlite_path;
        config.readonly = FLAGS_db_sqlite_readonly;
        config.busyTimeoutMs = FLAGS_db_sqlite_busy_timeout_ms;
        return config;
    }
}

#include "databaseSchema.hpp"

#include <array>
#include <string_view>

namespace chat2data
{
    bool MySQLConfig::validConfig() const
    {
        // 1. 检查文本能完整传给 C 客户端。2. 检查端口和超时。3. 校验证书时要求提供 CA 路径。
        const std::array<std::string_view, 6> fields{host, database, username, password, charset, tlsCaFile};
        for (const auto field : fields)
        {
            if (field.find('\0') != std::string_view::npos)
                return false;
        }

        const bool verifyCertificate = tlsMode == MySQLTlsMode::VerifyCA || tlsMode == MySQLTlsMode::VerifyIdentity;
        return !host.empty() && port > 0 && port <= 65535 && !database.empty() && !username.empty() && !charset.empty() && connectTimeoutSeconds > 0 && readTimeoutSeconds > 0 && writeTimeoutSeconds > 0 && (!verifyCertificate || !tlsCaFile.empty());
    }

    bool SQLiteConfig::validConfig() const
    {
        // 1. 校验本地文件路径。2. 检查锁等待时间。文件是否存在由 connect() 确认。
        return !path.empty() && path != ":memory:" && path.find('\0') == std::string::npos && busyTimeoutMs >= 0;
    }
}

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace chat2data
{
    enum class DBType
    {
        MYSQL, // 采用 MySQL 驱动
        SQLITE // 采用 SQLite 驱动
    };

    class DBConfig
    {
    public:
        /**
         * @brief 通过统一配置接口销毁具体配置。
         */
        virtual ~DBConfig() = default;
        /**
         * @brief 返回该配置对应的数据库类型。
         */
        virtual DBType getType() const = 0;
        /**
         * @brief 检查配置的字段和取值范围。
         * @return 配置字段可用于尝试连接时返回 true。
         */
        virtual bool validConfig() const = 0;
    };

    enum class MySQLTlsMode
    {
        Disabled,      // 不使用 TLS 连接，忽略 CA 文件。
        Preferred,     // 优先使用 TLS 连接，CA 文件为空时使用系统默认 CA。
        Required,      // 强制使用 TLS 连接，CA 文件为空时使用系统默认 CA。
        VerifyCA,      // 强制使用 TLS 连接，CA 文件为空时使用系统默认 CA，并验证服务器证书。
        VerifyIdentity // 强制使用 TLS 连接，CA 文件为空时使用系统默认 CA，并验证服务器证书和主机名。
    };

    struct MySQLConfig final : DBConfig
    {
        std::string host;                               // ip地址
        unsigned int port = 3306;                       // 端口号
        std::string database;                           // 数据库名
        std::string username;                           // 用户名
        std::string password;                           // 密码
        std::string charset = "utf8mb4";                // 默认为 utf8mb4，支持 utf8、latin1 等常用字符集
        unsigned int connectTimeoutSeconds = 5;         // 建立连接的超时时间，单位秒
        unsigned int readTimeoutSeconds = 30;           // 读取数据的超时时间，单位秒
        unsigned int writeTimeoutSeconds = 30;          // 写入数据的超时时间，单位秒
        MySQLTlsMode tlsMode = MySQLTlsMode::Preferred; // TLS 模式，默认为 Preferred，优先使用 TLS 连接
        std::string tlsCaFile;                          // TLS CA 文件路径，默认为空，表示使用系统默认的 CA 证书

        /**
         * @copydoc DBConfig::getType
         */
        DBType getType() const override { return DBType::MYSQL; }
        /**
         * @copydoc DBConfig::validConfig
         */
        bool validConfig() const override;
    };

    struct SQLiteConfig final : DBConfig
    {
        std::string path;         // 数据库文件路径，空字符串表示内存数据库
        bool readonly = true;     // 只读模式，默认为 true
        int busyTimeoutMs = 1000; // 数据库忙等待超时时间，单位毫秒，默认为 1000ms

        /**
         * @copydoc DBConfig::getType
         */
        DBType getType() const override { return DBType::SQLITE; }
        /**
         * @copydoc DBConfig::validConfig
         */
        bool validConfig() const override;
    };

    using PreparedParam = std::variant<std::monostate, std::int64_t, double, std::string, bool>;            // 预处理参数类型，规定类型为 int64_t、double、string、bool，空值使用 monostate 表示
    using PreparedParams = std::vector<PreparedParam>;                                                      // 预处理参数列表
    using Blob = std::vector<std::uint8_t>;                                                                 // 二进制数据类型
    using CellValue = std::variant<std::monostate, std::int64_t, std::uint64_t, double, std::string, Blob>; // 单元格值类型，规定类型为 int64_t、uint64_t、double、string、Blob，空值使用 monostate 表示
    using ResultRow = std::vector<CellValue>;                                                               // 查询结果行类型，列顺序排列的单元格值列表

    struct DriverError
    {
        int code;            // 错误码
        std::string message; // 错误信息
    };

    struct DriverStatus
    {
        std::optional<DriverError> error;

        /**
         * @brief 判断请求是否成功。
         * @return 执行成功时返回 true。
         */
        explicit operator bool() const { return !error.has_value(); }
    };

    // 模板化的元数据结果类型，包含执行状态和返回值
    template <typename T>
    struct MetadataResult : DriverStatus
    {
        T value;
    };

    // 查询结果类型，包含执行状态、列信息和数据行
    struct QueryResult : DriverStatus
    {
        std::vector<std::string> columnNames;                // 按查询列顺序排列的列名
        std::vector<std::optional<std::string>> columnTypes; // 按查询列顺序排列的列声明类型，空表示没有声明类型
        std::vector<ResultRow> rows;                         // 按查询列顺序排列的行数据
        std::uint64_t affectedRows = 0;                      // 受影响的行数，INSERT、UPDATE、DELETE 等写入操作返回的行数

        /**
         * @brief 返回实际读到的数据行数。
         */
        std::size_t rowCount() const { return rows.size(); }
        /**
         * @brief 返回结果列数，空结果也可以保留列信息。
         */
        std::size_t columnCount() const { return columnNames.size(); }
        /**
         * @brief 读取对应位置的数据行。
         * @param index 从 0 开始的行号。
         * @throws std::out_of_range 行号超出结果范围。
         */
        const ResultRow &rowAt(std::size_t index) const { return rows.at(index); }
    };

    struct DriverColumnInfo
    {
        std::string name;                            // 列名
        std::string type;                            // 数据库声明的类型，例如 VARCHAR(255)、INT、TEXT 等
        bool nullable = true;                        // 是否允许 NULL 值
        std::optional<std::string> defaultValue;     // 列的默认值，空表示没有默认值
        std::optional<bool> autoIncrement;           // 是否自增，空表示不确定
        std::optional<std::uint64_t> declaredLength; // 列声明的长度，例如 VARCHAR(255) 的长度为 255，空表示不确定
    };

    struct DriverIndexInfo
    {
        std::string name;                                // 索引名
        bool unique = false;                             // 是否唯一索引
        std::vector<std::optional<std::string>> columns; // 复合索引的列名，按索引顺序排列
    };

    struct TableInfo
    {
        std::string name;                      // 表名
        std::vector<DriverColumnInfo> columns; // 按数据库列顺序排列
        std::vector<std::string> primaryKey;   // 按数据库列顺序排列的主键列名，空表示没有主键
        std::vector<DriverIndexInfo> indexes;  // 按数据库索引顺序排列
        std::optional<std::string> comment;    // 表注释，空表示没有注释
    };
}

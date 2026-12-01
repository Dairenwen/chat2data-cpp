#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Json
{
    class Value;
}

namespace sw::redis
{
    class Redis;
}

namespace chat2data
{
    class Utils
    {
    public:
        // 生成 xxxx-xxxxxxxx-yyyy 格式的标识符；16 位计数器循环递增。
        static std::string GenerateUUID();

        // 生成 32 位十六进制凭证或六位数字验证码。
        static std::string GenerateSecureId();
        static std::string GenerateVerificationCode();

        // 密码记录包含算法版本、随机盐和派生哈希。
        static std::string HashPassword(const std::string &password);
        static bool VerifyPassword(const std::string &password, const std::string &record);

        // 检查字符是否为 ASCII 数字。
        static bool IsAsciiDigit(char ch) noexcept;

        // 将 ASCII 大写字母转换为小写，其余字节保持原样。
        static char ToAsciiLower(char ch) noexcept;
        static std::string ToAsciiLower(std::string_view text);

        // 返回去掉首尾 ASCII 空白后的原文本视图。
        static std::string_view TrimAsciiWhitespace(std::string_view text) noexcept;

        // 返回首个 UTF-8 字符的字节数。空输入返回 0，无法读取完整序列时按单字节前进。
        static std::size_t Utf8CharWidth(std::string_view text) noexcept;

        // 在 UTF-8 字符边界截取前 character_count 个字符，返回原文本视图。
        static std::string_view Utf8Prefix(std::string_view text, std::size_t character_count) noexcept;

        // 校验 UTF-8 编码，并检查字符数是否在上限内。
        static bool IsValidUtf8Length(std::string_view text, std::size_t max_characters) noexcept;

        // 用 Unicode 替换字符修复无效 UTF-8 序列，原样保留有效字节。
        static std::string ReplaceInvalidUtf8(std::string_view text);

        // 对原始字节进行带填充的 Base64 编码，输入可以包含空字节。输入超过编码器可处理的长度时抛出 std::length_error。
        static std::string EncodeBase64(std::string_view bytes);

        // 校验 FastDFS 文件 ID 的组名和远端路径格式。
        static bool IsCompleteFastDfsId(std::string_view file_id) noexcept;

        // 完整解析有限十进制数，支持符号和科学计数法，成功时写入 value。
        static bool ParseFiniteDouble(std::string_view text, double &value) noexcept;

        // 校验单个 ASCII 邮箱地址及完整域名的格式。
        static bool IsValidEmail(std::string_view email) noexcept;

        // 检查配置端口是否在 1～65535 范围内。
        static bool IsValidPort(std::int64_t port) noexcept;

        // 检查地址是否包含主机和有效端口，主机解析由调用方负责。
        static bool IsValidHostPort(std::string_view address) noexcept;

        // 解析 JSON 对象，格式错误或其他根节点类型统一返回 JSON 空值。
        static Json::Value ParseJsonObject(const std::string &text);

        // 读取对象中的字符串字段，缺失字段或其他类型统一返回空字符串。
        static std::string ReadJsonString(const Json::Value &object, const char *name);

        /**
         * @brief 获取当前系统时间。
         * @return Unix 时间戳，单位为毫秒。
         */
        static std::uint64_t NowMs();

        /**
         * @brief 解析缓存中的 JSON 对象。
         * @param text Redis 中读取的 JSON 字符串。
         * @return 解析后的 JSON 对象。
         * @note 解析失败或内容不是对象时抛出缓存格式异常。
         */
        static Json::Value ParseCacheJson(const std::string &text);

        /**
         * @brief 将 JSON 对象和有效期写入 Redis Hash 的 data 字段。
         * @param redis Redis 客户端。
         * @param key 缓存键。
         * @param value 待写入的 JSON 对象。
         * @param ttlMs 缓存有效期，单位为毫秒。
         * @note 使用 Redis 事务连续执行 HSET 和 PEXPIRE；失败时向调用方报告。
         */
        static void WriteCache(sw::redis::Redis &redis, const std::string &key, const Json::Value &value, std::uint64_t ttlMs);

        /**
         * @brief 读取 Redis Hash 的 data 字段。
         * @param redis Redis 客户端。
         * @param key 缓存键。
         * @return JSON 字符串；键不存在时为空。
         * @note 键存在但缺少 data 字段时抛出缓存格式异常。
         */
        static std::optional<std::string> ReadCache(sw::redis::Redis &redis, const std::string &key);
    };

    enum class SQLDialect
    {
        MySQL,
        SQLite
    };
    enum class SQLAccess
    {
        Read,
        Write
    };

    class SQLValidator
    {
    public:
        enum class Kind
        {
            Word,   // 普通单词
            Quoted, // 引用/反引号/方括号
            Symbol  // 单字符符号
        };

        struct Token
        {
            Kind kind;
            std::string text;
            std::size_t offset = 0; // 记录每个token的起始位置
            std::size_t length = 0; // 记录每个token的长度

            /**
             * @brief 判断词或符号是否与指定内容相同。
             * @param value 已转为 ASCII 小写的比较内容。
             */
            bool is(std::string_view value) const;
        };

        /**
         * @brief 判断字符是否可以作为 SQL 单词的一部分。
         * @param ch 原始字符字节，中文等多字节字符按原字节保留。
         */
        static bool isWord(unsigned char ch);

        /**
         * @brief 判断内容是否属于给定集合。
         * @param text 待比较的内容。
         * @param choices 可接受的内容列表，按原值精确比较。
         */
        static bool oneOf(std::string_view text, std::initializer_list<std::string_view> choices);

        /**
         * @brief 从开头的引号读取一整段引用内容。
         * @param sql 首字符为单引号、双引号、反引号或 SQLite 方括号的文本。
         * @param mysql 是否采用 MySQL 引用规则。
         * @param tokens 成功时追加一个引用词，并推进 sql。
         * @return 引用完整且符合当前检查规则时返回 true。
         */
        static bool readQuoted(std::string_view &sql, bool mysql, std::vector<Token> &tokens);

        /**
         * @brief 按数据库规则读取单条 SQL 中的词、引用内容和符号。
         * @param sql 原始语句。
         * @param mysql 是否采用 MySQL 的注释和引用规则。
         * @param tokens 接收结果，调用时清空旧内容，通过后再使用。
         * @return 通过时为空，失败时返回固定的错误说明。
         * @note 结果持有自己的文本，ASCII 字母统一转为小写。
         */
        static std::string_view tokenize(std::string_view sql, bool mysql, std::vector<Token> &tokens);

        /**
         * @brief 检查驱动支持的单条 SQL，发现受限操作时给出原因。
         * @param sql 要交给数据库的语句，数据值通过占位符绑定。
         * @param dialect 数据库使用的引用和注释规则。
         * @param access 查询或写入入口。
         * @return 通过时为空，拒绝时为固定错误说明。
         */
        static std::string_view Check(std::string_view sql, SQLDialect dialect, SQLAccess access);
    };
}

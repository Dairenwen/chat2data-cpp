#include "utils.hpp"
#include "BreezeUtil.hpp"
#include "errorHandler.hpp"

#include <algorithm>
#include <atomic>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <random>
#include <stdexcept>
#include <string_view>
#include <sw/redis++/redis.h>
#include <sw/redis++/transaction.h>
#include <sw/redis++/queued_redis.h>
#include <utility>

namespace chat2data
{
    namespace
    {
        constexpr std::string_view kPasswordVersion = "pbkdf2-sha256-v1$"; // 密码记录版本号，便于未来升级算法
        constexpr int kPasswordIterations = 600000;                        // 迭代次数，约 0.1 秒计算时间
        constexpr std::size_t kSaltBytes = 16;                             // 16 字节随机盐
        constexpr std::size_t kHashBytes = 32;                             // 32 字节派生哈希
        constexpr char kHexDigits[] = "0123456789abcdef";                  // 十六进制字符表

        bool IsAsciiLetter(char ch) noexcept
        {
            return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
        }

        bool IsAsciiAlnum(char ch) noexcept
        {
            return IsAsciiLetter(ch) || Utils::IsAsciiDigit(ch);
        }

        // 生成安全随机字节数组，使用 OpenSSL RAND_bytes()
        template <std::size_t Size>
        std::array<unsigned char, Size> SecureBytes()
        {
            std::array<unsigned char, Size> bytes{};
            if (RAND_bytes(bytes.data(), bytes.size()) != 1)
                throw Chat2DataException(ErrorCode::USER_CREDENTIAL_FAILURE);
            return bytes;
        }
        // 将字节数组编码为十六进制字符串
        template <std::size_t Size>
        std::string HexEncode(const std::array<unsigned char, Size> &bytes)
        {
            std::string result;
            result.reserve(2 * Size);
            for (const auto byte : bytes)
            {
                result += kHexDigits[byte >> 4];
                result += kHexDigits[byte & 0x0f];
            }
            return result;
        }
        // 派生密码哈希，使用 PBKDF2-HMAC-SHA256 算法。该算法需要自己设置迭代次数和盐值，返回固定长度的哈希值。
        std::string DerivePasswordHash(const std::string &password, std::string_view salt)
        {
            std::array<unsigned char, kHashBytes> hash{};
            if (password.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
                PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()),
                                  reinterpret_cast<const unsigned char *>(salt.data()), static_cast<int>(salt.size()),
                                  kPasswordIterations, EVP_sha256(), hash.size(), hash.data()) != 1)
                throw Chat2DataException(ErrorCode::USER_CREDENTIAL_FAILURE);
            return HexEncode(hash);
        }
    }

    // 生成 xxxx-xxxxxxxx-yyyy 格式的标识符；16 位计数器循环递增
    std::string Utils::GenerateSecureId()
    {
        return HexEncode(SecureBytes<16>());
    }

    // 生成六位数字验证码，使用安全随机数生成器。
    std::string Utils::GenerateVerificationCode()
    {
        std::string code;
        while (code.size() < 6)
        {
            for (const auto byte : SecureBytes<6>())
            {
                // 前 250 个取值能等概率映射到十个数字。
                if (byte < 250)
                    code += static_cast<char>('0' + byte % 10);
                if (code.size() == 6)
                    break;
            }
        }
        return code;
    }

    // 派生密码哈希，使用 PBKDF2-HMAC-SHA256 算法，先生成16字节随机盐，再使用盐和迭代次数派生哈希，返回带版本号、盐和哈希的字符串。
    std::string Utils::HashPassword(const std::string &password)
    {
        // 返回格式为 "pbkdf2-sha256-v1$<32 字符的盐>$<64 字符的哈希>"
        const auto salt = HexEncode(SecureBytes<kSaltBytes>());
        return std::string(kPasswordVersion) + salt + '$' + DerivePasswordHash(password, salt);
    }

    // 验证密码是否与记录的哈希匹配，使用 PBKDF2-HMAC-SHA256 算法
    bool Utils::VerifyPassword(const std::string &password, const std::string &record)
    {
        // 将记录拆分为版本号、盐和哈希，验证格式是否正确，若不正确则返回 false。然后使用盐和迭代次数派生哈希，并与记录中的哈希进行比较。
        constexpr auto separator = kPasswordVersion.size() + 2 * kSaltBytes;
        if (record.size() != separator + 1 + 2 * kHashBytes ||
            record.compare(0, kPasswordVersion.size(), kPasswordVersion) != 0 || record[separator] != '$')
            return false;

        const auto salt = std::string_view(record).substr(kPasswordVersion.size(), 2 * kSaltBytes);
        const auto hash = DerivePasswordHash(password, salt);
        return CRYPTO_memcmp(hash.data(), record.data() + separator + 1, hash.size()) == 0;
    }

    bool Utils::IsAsciiDigit(char ch) noexcept
    {
        return ch >= '0' && ch <= '9';
    }

    char Utils::ToAsciiLower(char ch) noexcept
    {
        return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch;
    }

    std::string Utils::ToAsciiLower(std::string_view text)
    {
        std::string lower(text);
        for (auto &ch : lower)
            ch = ToAsciiLower(ch);
        return lower;
    }

    std::string_view Utils::TrimAsciiWhitespace(std::string_view text) noexcept
    {
        constexpr std::string_view whitespace = " \t\n\r\f\v";
        const auto first = text.find_first_not_of(whitespace);
        if (first == std::string_view::npos)
            return {};
        return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
    }

    std::size_t Utils::Utf8CharWidth(std::string_view text) noexcept
    {
        if (text.empty())
            return 0;

        const auto first = static_cast<unsigned char>(text.front());
        std::size_t width = 1;
        if (first >= 0xC2 && first <= 0xDF)
            width = 2;
        else if (first >= 0xE0 && first <= 0xEF)
            width = 3;
        else if (first >= 0xF0 && first <= 0xF4)
            width = 4;

        // 检查续字节，使截断的序列可以逐字节继续处理。
        if (width > text.size())
            return 1;
        for (std::size_t i = 1; i < width; ++i)
        {
            if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80)
                return 1;
        }
        return width;
    }

    std::string_view Utils::Utf8Prefix(std::string_view text, std::size_t character_count) noexcept
    {
        std::size_t bytes = 0;
        for (std::size_t i = 0; i < character_count && bytes < text.size(); ++i)
            bytes += Utf8CharWidth(text.substr(bytes));
        return text.substr(0, bytes);
    }

    bool Utils::IsValidUtf8Length(std::string_view text, std::size_t max_characters) noexcept
    {
        while (!text.empty())
        {
            if (max_characters == 0)
                return false;
            --max_characters;

            const auto width = Utf8CharWidth(text);
            const auto first = static_cast<unsigned char>(text.front());
            if (width == 1 && first >= 0x80)
                return false;
            if (width >= 3)
            {
                // 限制编码范围，排除过长编码、代理区和 Unicode 范围外的值。
                const auto second = static_cast<unsigned char>(text[1]);
                if ((first == 0xE0 && second < 0xA0) || (first == 0xED && second >= 0xA0) ||
                    (first == 0xF0 && second < 0x90) || (first == 0xF4 && second >= 0x90))
                    return false;
            }
            text.remove_prefix(width);
        }
        return true;
    }

    std::string Utils::ReplaceInvalidUtf8(std::string_view value)
    {
        if (Utils::IsValidUtf8Length(value, value.size()))
            return std::string(value);
        std::string clean;
        while (!value.empty())
        {
            const auto width = Utils::Utf8CharWidth(value);
            const auto character = value.substr(0, width);
            if (Utils::IsValidUtf8Length(character, 1))
                clean += character;
            else
                clean += "\xef\xbf\xbd";
            value.remove_prefix(width);
        }
        return clean;
    }

    std::string Utils::EncodeBase64(std::string_view bytes)
    {
        if (bytes.empty())
            return {};
        if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max() / 4))
            throw std::length_error("Base64 输入超出长度限制");

        std::string encoded(4 * ((bytes.size() + 2) / 3) + 1, '\0');
        // 用 OpenSSL 的 EVP_EncodeBlock 把任意字节编码成标准 Base64 字符串
        const auto size = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(encoded.data()), reinterpret_cast<const unsigned char *>(bytes.data()), static_cast<int>(bytes.size()));
        encoded.resize(size);
        return encoded;
    }

    bool Utils::IsCompleteFastDfsId(std::string_view file_id) noexcept
    {
        if (file_id.find('/') == std::string_view::npos)
            return false;
        for (const unsigned char ch : file_id)
        {
            if (ch <= 0x20 || ch == 0x7f || ch == '\\')
                return false;
        }

        // 完整 ID 由组名和远端路径组成，每段都应是有效的名称。
        for (;;)
        {
            const auto slash = file_id.find('/');
            const auto part = file_id.substr(0, slash);
            if (part.empty() || part == "." || part == "..")
                return false;
            if (slash == std::string_view::npos)
                return true;
            file_id.remove_prefix(slash + 1);
        }
    }

    bool Utils::ParseFiniteDouble(std::string_view text, double &value) noexcept
    {
        // from_chars 自身支持负号。单独跳过前导加号，并要求数字只使用一个符号。
        if (!text.empty() && text.front() == '+')
        {
            text.remove_prefix(1);
            if (!text.empty() && text.front() == '-')
                return false;
        }
        if (text.empty())
            return false;

        double number;
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data(), end, number, std::chars_format::general);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(number))
            return false;
        value = number;
        return true;
    }

    bool Utils::IsValidEmail(std::string_view email) noexcept
    {
        constexpr std::size_t kMaxAddressBytes = 254;
        constexpr std::size_t kMaxLocalPartBytes = 64;
        constexpr std::size_t kMaxDomainLabelBytes = 63;
        constexpr std::string_view kLocalSymbols = "!#$%&'*+-/=?^_`{|}~.";

        const auto at = email.find('@');
        if (email.size() > kMaxAddressBytes || at == std::string_view::npos ||
            at == 0 || at > kMaxLocalPartBytes)
            return false;

        // 本地部分由非空的 dot-atom 段组成，保留常见的加号别名。
        const auto local = email.substr(0, at);
        if (local.front() == '.' || local.back() == '.' || local.find("..") != std::string_view::npos ||
            !std::all_of(local.begin(), local.end(), [kLocalSymbols](char ch)
                         { return IsAsciiAlnum(ch) || kLocalSymbols.find(ch) != std::string_view::npos; }))
            return false;

        auto domain = email.substr(at + 1);
        if (domain.find('.') == std::string_view::npos)
            return false;

        // 逐段校验 DNS 主机名，并用顶级域规则排除纯数字结尾和裸 IP。
        for (;;)
        {
            const auto dot = domain.find('.');
            const auto label = domain.substr(0, dot);
            if (label.empty() || label.size() > kMaxDomainLabelBytes ||
                !IsAsciiAlnum(label.front()) || !IsAsciiAlnum(label.back()) ||
                !std::all_of(label.begin(), label.end(), [](char ch)
                             { return IsAsciiAlnum(ch) || ch == '-'; }))
                return false;
            if (dot == std::string_view::npos)
                return std::any_of(label.begin(), label.end(), IsAsciiLetter);
            domain.remove_prefix(dot + 1);
        }
    }

    std::uint64_t Utils::NowMs()
    {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::system_clock::now().time_since_epoch())
                                              .count());
    }

    bool Utils::IsValidPort(std::int64_t port) noexcept
    {
        return port > 0 && port <= std::numeric_limits<std::uint16_t>::max();
    }

    bool Utils::IsValidHostPort(std::string_view address) noexcept
    {
        const auto colon = address.rfind(':');
        if (colon == std::string_view::npos || colon == 0 ||
            address.find_first_of("/ \t\r\n") != std::string_view::npos ||
            address.find('\0') != std::string_view::npos)
            return false;

        int port = 0;
        const auto end = address.data() + address.size();
        const auto parsed = std::from_chars(address.data() + colon + 1, end, port);
        return parsed.ec == std::errc{} && parsed.ptr == end && IsValidPort(port);
    }

    Json::Value Utils::ParseJsonObject(const std::string &text)
    {
        auto value = BreezeUtil::JSON::unserialize(text);
        return value && value->isObject() ? std::move(*value) : Json::Value{};
    }

    std::string Utils::ReadJsonString(const Json::Value &object, const char *name)
    {
        if (!object.isObject())
            return {};
        const auto &field = object[name];
        return field.isString() ? field.asString() : std::string{};
    }

    Json::Value Utils::ParseCacheJson(const std::string &text)
    {
        auto value = ParseJsonObject(text);
        if (value.isNull())
            throw Chat2DataException(ErrorCode::USER_CACHE_INVALID);
        return value;
    }

    void Utils::WriteCache(sw::redis::Redis &redis, const std::string &key, const Json::Value &value, std::uint64_t ttlMs)
    {
        auto text = BreezeUtil::JSON::serialize(value); // 存储序列化之后的JSON字符串
        if (!text)
            throw Chat2DataException(ErrorCode::USER_CACHE_INVALID);

        // MULTI/EXEC 内连续执行 HSET key data json 和 PEXPIRE key ttlMs。
        auto transaction = redis.transaction(false, false);
        transaction.hset(key, "data", *text).pexpire(key, static_cast<long long>(ttlMs));
        auto replies = transaction.exec();
        replies.get<long long>(0);
        replies.get<long long>(1);
    }

    std::optional<std::string> Utils::ReadCache(sw::redis::Redis &redis, const std::string &key)
    {
        // HGET 与 EXISTS 在同一事务执行，区分缓存未命中和缺少 data 字段。
        auto transaction = redis.transaction(false, false);
        transaction.hget(key, "data").exists(key);
        auto replies = transaction.exec();
        auto value = replies.get<sw::redis::OptionalString>(0); // 获取第一个命令的返回值，即 HGET 的结果
        if (!value && replies.get<long long>(1))
            throw Chat2DataException(ErrorCode::USER_CACHE_INVALID);
        return value ? std::optional<std::string>(*value) : std::nullopt;
    }

    std::string Utils::GenerateUUID()
    {
        // 各线程独立持有随机引擎，计数器在所有线程间共享。
        thread_local std::mt19937 generator(std::random_device{}()); // 使用随机设备初始化随机数生成器
        std::uniform_int_distribution<int> distribution(0, 255);     // 生成 0-255 的随机整数
        static std::atomic<std::uint16_t> counter{0};                // 各线程共享的 16 位计数器
        constexpr char digits[] = "0123456789abcdef";

        std::string uuid;
        uuid.reserve(18);
        for (int i = 0; i < 6; ++i)
        {
            if (i == 2)
            {
                uuid += '-';
            }
            const int byte = distribution(generator);
            uuid += digits[byte >> 4];
            uuid += digits[byte & 0x0f];
        }

        uuid += '-';
        const std::uint16_t value = counter.fetch_add(1, std::memory_order_relaxed); // 16 位计数器循环递增
        for (int shift = 12; shift >= 0; shift -= 4)
        {
            uuid += digits[(value >> shift) & 0x0f];
        }
        return uuid;
    }

    // 判断是否被引用，被引用的内容不能作为SQL关键字
    bool SQLValidator::Token::is(std::string_view value) const
    {
        return kind != Kind::Quoted && text == value;
    }

    // 全部转换为小写后判断是否是关键字
    bool SQLValidator::isWord(unsigned char ch)
    {
        const auto lower = chat2data::Utils::ToAsciiLower(static_cast<char>(ch));
        return (lower >= 'a' && lower <= 'z') || chat2data::Utils::IsAsciiDigit(static_cast<char>(ch)) || ch == '_' || ch == '$' || ch >= 128;
    }

    // 查找指定内容是否在给定集合中，按原值精确比较
    bool SQLValidator::oneOf(std::string_view text, std::initializer_list<std::string_view> choices)
    {
        return std::find(choices.begin(), choices.end(), text) != choices.end();
    }

    // 负责读取引用的内容
    bool SQLValidator::readQuoted(std::string_view &sql, bool mysql, std::vector<Token> &tokens)
    {
        const char close = sql.front() == '[' ? ']' : sql.front();
        for (std::size_t i = 1; i < sql.size(); ++i)
        {
            // MySQL 的反斜杠含义随会话模式变化。带反斜杠的值通过占位符传入。
            if (mysql && sql[i] == '\\')
                return false;
            if (sql[i] != close)
                continue;
            if (close != ']' && i + 1 < sql.size() && sql[i + 1] == close)
            {
                ++i;
                continue;
            }
            tokens.push_back({Kind::Quoted, chat2data::Utils::ToAsciiLower(sql.substr(1, i - 1))});
            sql.remove_prefix(i + 1);
            return true;
        }
        return false;
    }

    // 例如 SELECT id FROM orders; -- 备注。先区分注释和引用，再判断语句是否结束。
    std::string_view SQLValidator::tokenize(std::string_view sql, bool mysql, std::vector<Token> &tokens)
    {
        tokens.clear();
        // 1.拒绝空字节；
        if (sql.find('\0') != sql.npos)
            return "SQL 含有空字节";

        const auto *begin = sql.data();
        bool ended = false;
        while (!sql.empty())
        {
            // 跳过首尾空白：空格、\t、\n、\r、\f、\v
            if (chat2data::Utils::TrimAsciiWhitespace(sql.substr(0, 1)).empty())
            {
                sql.remove_prefix(1);
                continue;
            }
            const auto first = static_cast<unsigned char>(sql.front());
            const auto afterDash = sql.size() > 2 ? static_cast<unsigned char>(sql[2]) : 0xff;
            const bool dashComment = sql.substr(0, 2) == "--" && (!mysql || afterDash <= ' ' || afterDash == 0x7f);
            if (dashComment || (mysql && first == '#'))
            {
                const auto end = sql.find('\n');
                const auto line = sql.substr(0, end);
                if (const auto cr = line.find('\r'); cr != line.npos && (end == sql.npos || cr + 1 != end))
                    return "SQL 行注释中含有单独的回车";
                if (end == sql.npos)
                    break;
                sql.remove_prefix(end + 1);
                continue;
            }
            if (sql.substr(0, 2) == "/*")
            {
                if (mysql && (sql.substr(0, 3) == "/*!" || sql.substr(0, 3) == "/*+"))
                    return "SQL 含有可执行注释或优化器提示";
                const auto end = sql.find("*/", 2);
                if (end == sql.npos)
                    return "SQL 注释缺少结束符";
                if (mysql && sql.substr(2, end - 2).find("/*") != sql.npos)
                    return "SQL 含有嵌套注释";
                sql.remove_prefix(end + 2);
                continue;
            }
            // 每次只允许一条SQL语句执行，因此 SELECT 1; DROP TABLE x 会被拒绝
            if (ended)
                return "每次只执行一条 SQL";
            const auto *token_begin = sql.data(); // 记录跳过空白后的 token 开始位置
            if (first == ';')
            {
                ended = true;
                sql.remove_prefix(1);
                continue;
            }
            else if (first == '\'' || first == '"' || first == 0x60 || (!mysql && first == '['))
            {
                // 遇到 '、"、`，或非 MySQL 的 [，调用 readQuoted
                if (!readQuoted(sql, mysql, tokens))
                    return "SQL 引用不完整或使用了反斜杠，请用占位符传值";
            }
            else if (isWord(first))
            {
                // 连续 isWord 字符组成一个 Word token，统一转小写
                const auto end = std::find_if_not(sql.begin(), sql.end(), isWord);
                const auto length = static_cast<std::size_t>(end - sql.begin());
                tokens.push_back({Kind::Word, chat2data::Utils::ToAsciiLower(sql.substr(0, length))});
                sql.remove_prefix(length);
            }
            else
            {
                // 其他字符：每个字符生成一个 Symbol token
                tokens.push_back({Kind::Symbol, std::string(1, sql.front())});
                sql.remove_prefix(1);
            }
            tokens.back().offset = static_cast<std::size_t>(token_begin - begin);      // 记录 token 在原始 SQL 中的偏移量
            tokens.back().length = static_cast<std::size_t>(sql.data() - token_begin); // 记录 token 的长度
        }
        return {};
    }

    std::string_view SQLValidator::Check(std::string_view sql, SQLDialect dialect, SQLAccess access)
    {
        std::vector<Token> tokens;
        if (const auto error = tokenize(sql, dialect == SQLDialect::MySQL, tokens); !error.empty())
            return error;
        // 必须要以普通命令词开头
        if (tokens.empty() || tokens.front().kind != Kind::Word)
            return "SQL 缺少可识别的命令";
        const auto &command = tokens.front().text; // 取第一个token的text
        if (access == SQLAccess::Read)
        {
            // 读命令只允许select，Mysql下额外允许show、desc、describe
            if (command != "select" && !(dialect == SQLDialect::MySQL && oneOf(command, {"show", "desc", "describe"})))
                return "查询入口只接受受支持的读取命令";
        }
        else if (command == "create")
        {
            // create命令只允许后面接table、index、temp、temporary、unique，且必须是建表或建索引
            std::size_t type = 1;
            if (type < tokens.size() && (tokens[type].is("temp") || tokens[type].is("temporary") || tokens[type].is("unique")))
                ++type;
            if (type >= tokens.size() || (!tokens[type].is("table") && !tokens[type].is("index")))
                return "驱动只接受建表或建索引";
        }
        else if (!oneOf(command, {"insert", "update", "delete", "replace"}))
        {
            // 其他只支持insert、update、delete、replace，且必须是写入或建表命令
            return "写入入口只接受受支持的写入或建表命令";
        }

        std::size_t depth = 0; // 维护括号深度
        bool hasWhere = false; // 是否在外层出现过where语句
        // 遍历token来做危险特征检查
        for (std::size_t i = 0; i < tokens.size(); ++i)
        {
            const auto &token = tokens[i];
            if (token.is("("))
            {
                // 左括号深度+1，检查是否为受限的函数名
                ++depth;
                if (i > 0 && oneOf(tokens[i - 1].text, {"sleep", "benchmark", "load_file", "load_extension", "readfile", "writefile", "exec", "eval", "get_lock"}))
                    return "SQL 包含受限的函数";
            }
            else if (token.is(")"))
            {
                // 右括号深度-1，检查是否匹配
                if (depth == 0)
                    return "SQL 括号不匹配";
                --depth;
            }
            else if (depth == 0 && token.is("where"))
            {
                // 子查询里的 WHERE 不算外层 WHERE
                hasWhere = true;
            }

            // select操作中不能包含into outfile或into dumpfile，防止写入服务器文件
            if (token.is("into") && (command == "select" || (i + 1 < tokens.size() && (tokens[i + 1].is("outfile") || tokens[i + 1].is("dumpfile")))))
                return "SQL 包含受限的输出操作";
            // create操作中不能包含directory、tablespace、connection，防止建表时指定受限的存储选项
            if (command == "create" && depth == 0 && (token.is("directory") || token.is("tablespace") || token.is("connection")))
                return "建表语句包含受限的存储选项";
            // create操作中必须指定engine=innodb，防止建表时使用受限的存储引擎
            if (command == "create" && depth == 0 && token.is("engine"))
            {
                auto value = i + 1;
                if (value < tokens.size() && tokens[value].is("="))
                    ++value;
                if (value >= tokens.size() || tokens[value].text != "innodb")
                    return "建表语句只接受 InnoDB 引擎选项";
            }
        }
        if (depth != 0)
            return "SQL 括号不匹配";
        // 外层 UPDATE 或 DELETE 必须有 WHERE 条件，防止误操作9
        if (oneOf(command, {"update", "delete"}) && !hasWhere)
            return "更新或删除需要外层 WHERE 条件";
        return {};
    }
}

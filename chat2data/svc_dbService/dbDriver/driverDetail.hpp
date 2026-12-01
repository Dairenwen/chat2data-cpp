#pragma once

#include "databaseSchema.hpp"

#include <cmath>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace chat2data::driverDetail
{
    constexpr int InvalidInput = -1;
    constexpr int NotConnected = -2;
    constexpr int UnexpectedResult = -3;
    constexpr int MissingTable = -4;
    constexpr int SQLRejected = -5;

    /**
     * @brief 构造失败结果，数据部分保持为空。
     * @param code 驱动或底层数据库返回的错误码。
     * @param message 供调用方定位问题的错误说明。
     */
    template <typename Result>
    Result failed(int code, std::string message)
    {
        Result result{};
        result.error = DriverError{code, std::move(message)};
        return result;
    }

    /**
     * @brief 引用单个数据库标识符，内部出现的引号重复写一次。
     * @param name 原始标识符。
     * @param delimiter 数据库对应的标识符引号。
     * @return 例如 SQLite 中名称 a"b 写成 "a""b"。
     */
    inline std::string quote(std::string_view name, char delimiter)
    {
        if (name.empty() || name.find('\0') != std::string_view::npos)
            throw std::invalid_argument("标识符为空或包含 NUL");

        std::string result(1, delimiter);
        for (const auto character : name)
        {
            if (character == delimiter)
                result += delimiter;
            result += character;
        }
        result += delimiter;
        return result;
    }

    /** @brief 判断名称是否非空且可以完整传给数据库。 */
    inline bool validIdentifier(std::string_view name)
    {
        return !name.empty() && name.find('\0') == std::string_view::npos;
    }

    /**
     * @brief 检查参数能否按指定类型传给数据库。
     * @note 小数参数使用有限值，避免 SQLite 将 NaN 作为 SQL NULL 存储。
     */
    inline bool validParam(const PreparedParam &param)
    {
        const auto *number = std::get_if<double>(&param);
        return !number || std::isfinite(*number);
    }
}

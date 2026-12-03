#pragma once

#include "database.hpp"
#include "utils.hpp"

namespace chat2data
{
    class DBQueryUtils
    {
    public:
        /**
         * @brief 按驱动方言引用并拼接标识符，用于投影、排序和建表。
         */
        static std::string QuoteColumns(const IDatabase &database, const std::vector<std::string> &names);
        /**
         * @brief 按表结构记录的顺序提取列名。
         */
        static std::vector<std::string> ColumnNames(const TableInfo &schema);
        /**
         * @brief 将驱动返回的整数或精确数字文本转换为非负计数。
         */
        static std::uint64_t ReadCount(const CellValue &value);
    };

    // 识别能核对全部表和列引用的单表 SQL。语法与驱动检查共同约束执行范围。
    class DBSql
    {
    public:
        enum class Kind
        {
            Select,   // 返回表中数据的查询。
            Describe, // 返回授权表结构的查询。
            Write     // 在工作副本上执行的行级修改。
        };

        /**
         * @brief 识别受支持的单表语句种类和原表名。
         * @param sql 原始 SQL，存储期限覆盖本分析对象的使用过程。
         */
        DBSql(std::string_view sql, SQLDialect dialect);
        Kind Operation() const { return _kind; }
        const std::string &Table() const { return _table; }

        /**
         * @brief 校验可见列及参数数量，并改写已定位的表引用和投影。
         * @param actual 通过归属检查的实际原表或副本表名。
         * @param max_rows 查询可返回的最大行数。
         * @param params 调用方已提供的参数数量。
         */
        std::string Bind(const IDatabase &database, const TableInfo &visible, std::string_view actual, std::uint32_t max_rows, std::size_t params) const;

    private:
        friend class DBSqlParser;

        std::string_view _sql; // 用于保留未改写的原文片段。
        SQLDialect _dialect;
        std::vector<SQLValidator::Token> _tokens;
        Kind _kind;
        std::size_t _table_index; // 主表引用在词序列中的位置。
        std::string _table;
    };
}

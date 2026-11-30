#pragma once

#include "databaseSchema.hpp"

#include <string_view>

namespace chat2data
{
    /**
     * @brief MySQL 和 SQLite 的统一连接接口。
     * @note 每个对象持有一条连接，同一对象上的操作由调用方依次执行。
     */
    class IDatabase
    {
    public:
        /**
         * @brief 通过统一接口销毁驱动并释放连接。
         */
        virtual ~IDatabase() = default;
        /**
         * @brief 打开已配置的数据库连接，已建立的连接可继续使用。
         * @return 建连状态，失败时带驱动错误。
         */
        virtual DriverStatus connect() = 0;
        /**
         * @brief 关闭连接并释放数据库资源。
         * @return 关闭状态。
         */
        virtual DriverStatus disconnect() = 0;
        /**
         * @brief 确认当前连接仍可使用。
         * @return 检查状态，连接异常时带驱动错误。
         */
        virtual DriverStatus ping() = 0;
        /**
         * @brief 读取当前数据库的常规表名。
         * @return 按名称排序的表名和执行状态。
         */
        virtual MetadataResult<std::vector<std::string>> listTables() = 0;
        /**
         * @brief 读取常规表的列、主键和索引。
         * @param tableName 单独的实际表名。
         * @return 按数据库列顺序排列的结构和执行状态。
         */
        virtual MetadataResult<TableInfo> getTableStruct(std::string_view tableName) = 0;

        /**
         * @brief 执行返回列和数据行的单条 SQL。
         * @param sql 查询语句，例如 SELECT name FROM student WHERE id = ?。
         * @param params 按问号出现的顺序排列的参数。
         * @return 列信息、数据行和执行状态。
         */
        virtual QueryResult executeQuery(std::string_view sql, const PreparedParams &params = {}) = 0;
        /**
         * @brief 执行单条写入或结构变更 SQL。
         * @param sql 写入语句，例如 UPDATE student SET name = ? WHERE id = ?。
         * @param params 按问号出现的顺序排列的参数。
         * @return 写入影响行数和执行状态。
         */
        virtual QueryResult executeModify(std::string_view sql, const PreparedParams &params = {}) = 0;

        /**
         * @brief 在当前连接开启事务。
         * @return 开启结果。
         */
        virtual DriverStatus beginTransaction() = 0;
        /**
         * @brief 保存当前事务内的修改。
         * @return 提交结果。
         */
        virtual DriverStatus commit() = 0;
        /**
         * @brief 撤销当前事务内的修改。
         * @return 回滚结果。
         */
        virtual DriverStatus rollback() = 0;

        /**
         * @brief 按数据库规则为一个标识符加引号。
         * @param name 单独的表名、库名或列名。
         * @return 已引用的名称，例如 SQLite 的 "order items"。
         * @throws std::invalid_argument 名称为空或含 NUL。
         */
        virtual std::string quoteIdentifier(std::string_view name) const = 0;
        /**
         * @brief 将已确认的 Excel 类型转换成列声明。
         * @param excelType Excel 解析后的类型标记，例如 DOUBLE。
         * @return 可用于建表的数据库类型，例如 DOUBLE 或 REAL。
         * @throws std::invalid_argument 类型标记超出支持范围。
         */
        virtual std::string convertExcelTypeToSql(std::string_view excelType) const = 0;
    };
}

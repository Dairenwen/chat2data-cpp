#pragma once

#include "database.hpp"

#include <memory>

struct sqlite3;

namespace chat2data
{
    class SQLiteDatabase final : public IDatabase
    {
    public:
        /**
         * @brief 保存 SQLite 设置，供随后建立连接。
         * @param config 本次连接的设置。
         */
        explicit SQLiteDatabase(SQLiteConfig config);

        /**
         * @copydoc IDatabase::connect
         */
        DriverStatus connect() override;
        /**
         * @copydoc IDatabase::disconnect
         */
        DriverStatus disconnect() override;
        /**
         * @copydoc IDatabase::ping
         */
        DriverStatus ping() override;
        /**
         * @copydoc IDatabase::listTables
         */
        MetadataResult<std::vector<std::string>> listTables() override;
        /**
         * @copydoc IDatabase::getTableStruct
         */
        MetadataResult<TableInfo> getTableStruct(std::string_view tableName) override;
        /**
         * @copydoc IDatabase::executeQuery
         */
        QueryResult executeQuery(std::string_view sql, const PreparedParams &params = {}) override;
        /**
         * @copydoc IDatabase::executeModify
         */
        QueryResult executeModify(std::string_view sql, const PreparedParams &params = {}) override;
        /**
         * @copydoc IDatabase::beginTransaction
         */
        DriverStatus beginTransaction() override;
        /**
         * @copydoc IDatabase::commit
         */
        DriverStatus commit() override;
        /**
         * @copydoc IDatabase::rollback
         */
        DriverStatus rollback() override;
        /**
         * @copydoc IDatabase::quoteIdentifier
         */
        std::string quoteIdentifier(std::string_view name) const override;
        /**
         * @copydoc IDatabase::convertExcelTypeToSql
         */
        std::string convertExcelTypeToSql(std::string_view excelType) const override;

    private:
        struct CloseConnection
        {
            /**
             * @brief 销毁底层连接句柄。
             */
            void operator()(sqlite3 *connection) const noexcept;
        };

        /**
         * @brief 执行 SQL 并按入口要求整理结果。
         * @param query true 时读取结果列，false 时返回写入结果。
         */
        QueryResult execute(std::string_view sql, const PreparedParams &params, bool query);
        SQLiteConfig _config;
        std::unique_ptr<sqlite3, CloseConnection> _connection;
    };
}

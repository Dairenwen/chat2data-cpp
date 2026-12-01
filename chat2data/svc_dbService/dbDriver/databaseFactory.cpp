#include "databaseFactory.hpp"

#include "mysqlDatabase.hpp"
#include "sqliteDatabase.hpp"

namespace chat2data
{
    DatabaseFactory::DatabaseFactory()
    {
        registerDriver(DBType::MYSQL, [](const DBConfig &config) -> std::unique_ptr<IDatabase>
                       {
                            const auto *mysql = dynamic_cast<const MySQLConfig *>(&config);
                            return mysql ? std::make_unique<MySQLDatabase>(*mysql) : nullptr; });
        registerDriver(DBType::SQLITE, [](const DBConfig &config) -> std::unique_ptr<IDatabase>
                       {
                            const auto *sqlite = dynamic_cast<const SQLiteConfig *>(&config);
                            return sqlite ? std::make_unique<SQLiteDatabase>(*sqlite) : nullptr; });
    }

    bool DatabaseFactory::registerDriver(DBType type, Creator creator)
    {
        if (!creator)
            return false;
        auto entry = std::make_shared<const Creator>(std::move(creator));
        const std::lock_guard<std::mutex> lock(_mutex);
        return _creators.try_emplace(type, std::move(entry)).second; // 没有则插入成功，已经存在返回false
    }

    std::vector<DBType> DatabaseFactory::supportedTypes() const
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        std::vector<DBType> types;
        for (const auto &entry : _creators)
            types.push_back(entry.first);
        return types;
    }

    bool DatabaseFactory::supports(DBType type) const
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        return _creators.count(type) != 0;
    }

    std::unique_ptr<IDatabase> DatabaseFactory::createDatabase(const DBConfig &config) const
    {
        // 1. 从登记表取出函数。2. 释放锁。3. 调用创建函数，此时它也可以查询工厂。
        if (!config.validConfig())
            return nullptr;

        std::shared_ptr<const Creator> creator;
        {
            const std::lock_guard<std::mutex> lock(_mutex);
            const auto found = _creators.find(config.getType());
            if (found == _creators.end())
                return nullptr;
            creator = found->second;
        }
        return (*creator)(config);
    }
}

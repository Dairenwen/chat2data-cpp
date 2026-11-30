#pragma once

#include "database.hpp"

#include <functional>
#include <map>
#include <memory>
#include <mutex>

namespace chat2data
{
    class DatabaseFactory
    {
    public:
        using Creator = std::function<std::unique_ptr<IDatabase>(const DBConfig &)>;

        /**
         * @brief 登记项目内置的 MySQL 和 SQLite 驱动。
         */
        DatabaseFactory();
        /**
         * @brief 为新类型登记驱动创建函数。
         * @param type 数据库类型。
         * @param creator 接收该类型配置的创建函数。
         * @return 登记成功时返回 true，重复登记保留原创建函数。
         */
        bool registerDriver(DBType type, Creator creator);
        /**
         * @brief 获取已登记的数据库类型。
         * @return 当前登记表的类型快照。
         */
        std::vector<DBType> supportedTypes() const;
        /**
         * @brief 查询某种数据库类型是否已登记。
         */
        bool supports(DBType type) const;
        /**
         * @brief 校验配置并创建驱动对象。
         * @param config 本次连接的数据库配置。
         * @return 可以调用 connect() 的驱动对象。配置错误或类型缺失时返回空指针。
         */
        std::unique_ptr<IDatabase> createDatabase(const DBConfig &config) const;

    private:
        mutable std::mutex _mutex;
        std::map<DBType, std::shared_ptr<const Creator>> _creators;
    };
}

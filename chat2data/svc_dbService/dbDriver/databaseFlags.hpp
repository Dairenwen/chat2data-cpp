#pragma once

#include "databaseSchema.hpp"

namespace chat2data
{
    /**
     * @brief 从已解析的 gflags 参数取得 MySQL 连接设置。
     * @return 可交给 DatabaseFactory 的配置，连接由调用方另行建立。
     */
    MySQLConfig MySQLConfigFromFlags();

    /**
     * @brief 从已解析的 gflags 参数取得 SQLite 文件路径、打开模式和锁等待时间。
     * @return 可交给 DatabaseFactory 的配置。
     */
    SQLiteConfig SQLiteConfigFromFlags();
}

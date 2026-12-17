#pragma once

#include "chatSessionEntity.hpp"

#include <json/json.h>
#include <memory>
#include <odb/transaction.hxx>
#include <vector>

namespace sw::redis
{
    class Redis;
}

namespace chat2data
{
    // 管理 MySQL 中的 AI 业务会话和对应的 Redis 缓存。
    class AIData
    {
    public:
        /**
         * @brief 使用业务库和缓存客户端构造会话存储。
         * @param database_name 业务库名，用作 Redis 键的命名空间。
         */
        AIData(std::shared_ptr<odb::database> database, std::shared_ptr<sw::redis::Redis> redis, std::string database_name);

        // 开启一次业务库事务，行锁随事务完成而释放。
        odb::transaction Begin();
        // 新增会话，并由 ODB 将自增主键填入实体。
        void Insert(ChatSessionEntity &session);
        // 更新会话后清理对应缓存。
        void Update(const ChatSessionEntity &session);
        // 在行锁内清理缓存，再将会话标为删除中。
        void MarkDeleting(ChatSessionEntity &session);
        // 删除业务会话，在当前事务提交前完成延迟双删的第二次清理。
        void Delete(const ChatSessionEntity &session);
        // 在调用方的事务中按聊天会话 ID 锁行并读取，查无记录时返回空指针。
        std::unique_ptr<ChatSessionEntity> Lock(const std::string &id);
        // 锁定指定用户的会话，供关联、删除和缓存回填使用。
        std::unique_ptr<ChatSessionEntity> LockOwned(const std::string &user, const std::string &id);
        // 锁定文件记录，核对它是指定用户已就绪的 Excel 文件。
        void CheckExcelFile(const std::string &user, const std::string &file);

        // 从 MySQL 列出用户已就绪的会话，供会话列表使用。
        std::vector<ChatSessionEntity> ListReady(const std::string &user);
        // 查找某份 Excel 文件关联的就绪或删除中会话。
        std::vector<ChatSessionEntity> ListFile(const std::string &user, const std::string &file);
        // 找出启动时需要继续处理的创建中和删除中记录。
        std::vector<ChatSessionEntity> ListUnfinished();

        /**
         * @brief 读取属于当前用户的已就绪会话。
         * @note 缓存未命中时，在 MySQL 会话行锁内读取并回填，缓存保留三天。
         */
        ChatSessionEntity ReadReady(const std::string &id, const std::string &user);
        // 读取公开模型目录，未命中或配置变化时使用当前目录回填。
        Json::Value ReadModels(const Json::Value &catalog);

    private:
        // 拼接当前业务库下的单条会话缓存键。
        std::string SessionKey(const std::string &id) const;

        std::shared_ptr<odb::database> _database;
        std::shared_ptr<sw::redis::Redis> _redis;
        std::string _prefix;
    };
}

#include "aiData.hpp"

#include "chatSessionEntity-odb.hxx"
#include "errorHandler.hpp"
#include "fileInfoEntity-odb.hxx"
#include "utils.hpp"

#include <bthread/bthread.h>
#include <odb/database.hxx>
#include <sw/redis++/redis.h>
#include <utility>

namespace chat2data
{
    namespace
    {
        using Query = odb::query<ChatSessionEntity>;

        Json::Value Encode(const ChatSessionEntity &session)
        {
            // 单条会话缓存保存业务元数据，聊天正文与图表由 ModelBridge 管理。
            Json::Value value(Json::objectValue);
            value["chatSessionId"] = session.chatSessionId;
            value["userId"] = session.userId;
            value["sessionType"] = session.sessionType;
            value["modelName"] = session.modelName;
            value["status"] = session.status;
            if (!session.fileId.null())
                value["fileId"] = session.fileId.get();
            if (!session.dbConnectionInfo.null())
                value["dbConnectionInfo"] = session.dbConnectionInfo.get();
            return value;
        }

        ChatSessionEntity Decode(const Json::Value &value)
        {
            // 文件与数据库信息按场景选填，缺少的字段保留实体中的空值。
            ChatSessionEntity session;
            session.chatSessionId = value["chatSessionId"].asString();
            session.userId = value["userId"].asString();
            session.sessionType = value["sessionType"].asString();
            session.modelName = value["modelName"].asString();
            session.status = value["status"].asString();
            if (value.isMember("fileId"))
                session.fileId = value["fileId"].asString();
            if (value.isMember("dbConnectionInfo"))
                session.dbConnectionInfo = value["dbConnectionInfo"].asString();
            return session;
        }

        std::vector<ChatSessionEntity> List(odb::database &database, const Query &query)
        {
            odb::transaction transaction(database.begin());
            // 在事务内读完查询结果，调用方拿到独立的会话记录。
            std::vector<ChatSessionEntity> sessions;
            for (const auto &session : database.query<ChatSessionEntity>(query))
                sessions.push_back(session);
            transaction.commit();
            return sessions;
        }
    }

    AIData::AIData(std::shared_ptr<odb::database> database, std::shared_ptr<sw::redis::Redis> redis, std::string database_name)
        : _database(std::move(database)), _redis(std::move(redis)), _prefix("ai:" + database_name + ":")
    {
    }

    odb::transaction AIData::Begin() { return odb::transaction(_database->begin()); }
    void AIData::Insert(ChatSessionEntity &session) { _database->persist(session); }

    void AIData::Update(const ChatSessionEntity &session)
    {
        _database->update(session);
        _redis->del(SessionKey(session.chatSessionId));
    }

    void AIData::MarkDeleting(ChatSessionEntity &session)
    {
        // 首次清理时持有行锁，后续回填会读到删除中的状态。
        _redis->del(SessionKey(session.chatSessionId));
        session.status = "deleting";
        _database->update(session);
    }

    void AIData::Delete(const ChatSessionEntity &session)
    {
        _database->erase(session);
        // 第二次清理放在提交前，失败时保留删除中的记录供恢复。
        bthread_usleep(500000);
        _redis->del(SessionKey(session.chatSessionId));
    }

    std::unique_ptr<ChatSessionEntity> AIData::Lock(const std::string &id)
    {
        // 获取行锁
        std::unique_ptr<ChatSessionEntity> session(_database->query_one<ChatSessionEntity>((Query::chatSessionId == id) + "FOR UPDATE"));
        // 数据库返回候选行后，再按原字符串精确匹配会话 ID。
        if (session && session->chatSessionId != id)
            session.reset();
        return session;
    }

    std::unique_ptr<ChatSessionEntity> AIData::LockOwned(const std::string &user, const std::string &id)
    {
        auto row = Lock(id); // 获取行锁后再核对归属
        if (!row || row->userId != user)
            throw Chat2DataException(ErrorCode::AI_SESSION_UNAVAILABLE);
        return row;
    }

    void AIData::CheckExcelFile(const std::string &user, const std::string &file)
    {
        using FileQuery = odb::query<FileInfoEntity>;
        // 获取行锁后再核对状态
        std::unique_ptr<FileInfoEntity> row(_database->query_one<FileInfoEntity>((FileQuery::fileId == file) + "FOR UPDATE"));
        // 关联只使用当前用户名下、已完成导入的 Excel 文件。
        if (!row || row->fileId != file || row->userId != user || row->fileExt != "xlsx" || row->status != "ready")
            throw Chat2DataException(ErrorCode::AI_DATA_UNAVAILABLE);
    }

    std::vector<ChatSessionEntity> AIData::ListReady(const std::string &user)
    {
        return List(*_database, Query::userId == user && Query::status == "ready");
    }

    std::vector<ChatSessionEntity> AIData::ListFile(const std::string &user, const std::string &file)
    {
        // 整文件清理同时查找处于删除中的会话，便于接着完成上次操作。
        return List(*_database, Query::userId == user && Query::fileId == file && Query::sessionType == "excel" && (Query::status == "ready" || Query::status == "deleting"));
    }

    std::vector<ChatSessionEntity> AIData::ListUnfinished()
    {
        return List(*_database, Query::status == "creating" || Query::status == "deleting");
    }

    ChatSessionEntity AIData::ReadReady(const std::string &id, const std::string &user)
    {
        const auto key = SessionKey(id);
        if (const auto cached = Utils::ReadCache(*_redis, key))
        {
            // 命中后仍按本轮身份核对缓存中的所有者与就绪状态。
            auto session = Decode(Utils::ParseCacheJson(*cached));
            if (session.userId != user || session.status != "ready")
                throw Chat2DataException(ErrorCode::AI_SESSION_UNAVAILABLE);
            return session;
        }

        // 删除与回填使用同一行锁。处于删除中的记录留给删除重试。
        auto transaction = Begin();
        const auto session = LockOwned(user, id);
        if (session->status != "ready")
            throw Chat2DataException(ErrorCode::AI_SESSION_UNAVAILABLE);
        // 持有行锁时回填 Redis，随后提交事务，缓存有效期为三天。
        Utils::WriteCache(*_redis, key, Encode(*session), 3ULL * 24 * 60 * 60 * 1000);
        transaction.commit();
        return *session;
    }

    Json::Value AIData::ReadModels(const Json::Value &catalog)
    {
        const auto key = _prefix + "models";
        if (const auto cached = Utils::ReadCache(*_redis, key))
        {
            const auto value = Utils::ParseCacheJson(*cached);
            // 每次启动载入固定模型配置，配置发布后用当前目录替换旧列表。
            if (value == catalog)
                return value;
        }
        // 缓存缺失或配置已更新时，以当前公开模型目录回填十分钟
        Utils::WriteCache(*_redis, key, catalog, 10ULL * 60 * 1000);
        return catalog;
    }

    std::string AIData::SessionKey(const std::string &id) const
    {
        return _prefix + "session:" + id;
    }
}

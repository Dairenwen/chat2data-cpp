#pragma once

#include "dbBusiness.hpp"
#include "dbService.pb.h"

namespace odb
{
    class database;
}

class SvcChannels;

namespace chat2data
{
    /**
     * @brief 构建 ODB 元数据查询、文件服务 RPC 和 FastDFS 下载适配。
     * @param metadata 固定文件元数据使用的 ODB 数据库。
     * @param channels 文件子服务的发现信道。
     * @param file_service 文件子服务的注册名称。
     * @param timeout_ms 文件定位 RPC 的超时毫秒数。
     */
    DBFileDependencies MakeDBFileDependencies(std::shared_ptr<odb::database> metadata, std::shared_ptr<SvcChannels> channels, std::string file_service, int timeout_ms);

    // 校验数据库 RPC 上下文并将业务结果转换为协议消息。
    class DBServiceImpl final : public chat2Data::DatabaseService
    {
    public:
        /**
         * @brief 持有数据库业务引用，业务对象需覆盖全部 RPC 生命周期。
         */
        explicit DBServiceImpl(DBBusiness &business);

        /**
         * @brief 校验 MySQL 或 SQLite 请求，返回新建连接 ID。
         */
        void ConnectDatabase(google::protobuf::RpcController *controller, const chat2Data::ConnectDatabaseRequest *request,
                             chat2Data::ConnectDatabaseResponse *response, google::protobuf::Closure *done) override;

        /**
         * @brief 校验连接归属并关闭连接，清理关联副本。
         */
        void DisconnectDatabase(google::protobuf::RpcController *controller, const chat2Data::DisconnectDatabaseRequest *request,
                                chat2Data::DisconnectDatabaseResponse *response, google::protobuf::Closure *done) override;

        /**
         * @brief 按用户和连接返回授权原表名称。
         */
        void ListTables(google::protobuf::RpcController *controller, const chat2Data::ListTablesRequest *request,
                        chat2Data::ListTablesResponse *response, google::protobuf::Closure *done) override;

        /**
         * @brief 返回同一物理表的列结构和数据页。
         */
        void GetTableData(google::protobuf::RpcController *controller, const chat2Data::GetTableDataRequest *request,
                          chat2Data::GetTableDataResponse *response, google::protobuf::Closure *done) override;

        /**
         * @brief 返回当前连接或 Excel 会话的工作副本状态。
         */
        void GetConnTempTables(google::protobuf::RpcController *controller, const chat2Data::GetConnTempTablesRequest *request,
                               chat2Data::GetConnTempTablesResponse *response, google::protobuf::Closure *done) override;

        /**
         * @brief 返回授权表的列定义、主键和索引。
         */
        void GetTableStruct(google::protobuf::RpcController *controller, const chat2Data::GetTableStructRequest *request,
                            chat2Data::GetTableStructResponse *response, google::protobuf::Closure *done) override;

        /**
         * @brief 读取原表或工作副本的样本行。
         */
        void GetSampleData(google::protobuf::RpcController *controller, const chat2Data::GetSampleDataRequest *request,
                           chat2Data::GetSampleDataResponse *response, google::protobuf::Closure *done) override;

        /**
         * @brief 转换绑定参数，返回查询行或写入的影响行数。
         */
        void ExecuteSQL(google::protobuf::RpcController *controller, const chat2Data::ExecuteSQLRequest *request,
                        chat2Data::ExecuteSQLResponse *response, google::protobuf::Closure *done) override;

        /**
         * @brief 按上传批次导入整批工作表并返回表映射。
         */
        void ImportExcelData(google::protobuf::RpcController *controller, const chat2Data::ImportExcelDataRequest *request,
                             chat2Data::ImportExcelDataResponse *response, google::protobuf::Closure *done) override;

        /**
         * @brief 按原件批次清理动态表和对应的工作副本。
         */
        void DropTableExcel(google::protobuf::RpcController *controller, const chat2Data::DropTableExcelRequest *request,
                            chat2Data::DropTableExcelResponse *response, google::protobuf::Closure *done) override;

        /**
         * @brief 供 AI 删除单条 Excel 会话时释放该会话的工作副本。
         */
        void ReleaseExcelSession(google::protobuf::RpcController *controller, const chat2Data::ReleaseExcelSessionRequest *request,
                                 chat2Data::ReleaseExcelSessionResponse *response, google::protobuf::Closure *done) override;

        /**
         * @brief 关闭目标用户的普通数据库连接。
         */
        void DeleteUserAllConn(google::protobuf::RpcController *controller, const chat2Data::DeleteUserAllConnRequest *request,
                               chat2Data::DeleteUserAllConnResponse *response, google::protobuf::Closure *done) override;

        /**
         * @brief 按业务文件 ID 查询 SQLite 是否仍有连接占用，供文件子服务删除前调用。
         */
        void IsSQLiteFileInUse(google::protobuf::RpcController *controller, const chat2Data::IsSQLiteFileInUseRequest *request,
                               chat2Data::IsSQLiteFileInUseResponse *response, google::protobuf::Closure *done) override;

    private:
        DBBusiness &_business;
    };
}

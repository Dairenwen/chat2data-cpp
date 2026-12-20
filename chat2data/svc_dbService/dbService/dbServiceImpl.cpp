#include "dbServiceImpl.hpp"

#include "BreezeFDFS.hpp"
#include "BreezeLog.hpp"
#include "BreezeRPC.hpp"
#include "fileInfoEntity-odb.hxx"
#include "fileService.pb.h"
#include "utils.hpp"
#include "worksheetEntity-odb.hxx"

#include <brpc/closure_guard.h>
#include <charconv>
#include <cmath>
#include <limits>
#include <odb/database.hxx>
#include <odb/transaction.hxx>
#include <type_traits>
#include <utility>
#include <string_view>

namespace chat2data
{
    namespace
    {
        // 检查ID合法性
        void CheckId(std::string_view id, std::size_t max_length = 128)
        {
            if (id.empty() || id.find('\0') != id.npos || !Utils::IsValidUtf8Length(id, max_length))
                throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
        }

        // 检查ID合法性并返回DBContext对象
        template <typename Request>
        DBContext Identity(const Request &request)
        {
            CheckId(request.session_id());
            CheckId(request.user_id(), 32);
            return {request.request_id(), request.session_id(), request.user_id(), {}, {}, {}};
        }

        // 先获得请求上下文信息，更新连接ID
        template <typename Request>
        DBContext Connection(const Request &request)
        {
            auto context = Identity(request);
            CheckId(request.connection_id());
            context.connection = request.connection_id();
            return context;
        }

        // 获取连接信息并检查文件和聊天会话ID，返回DBContext对象
        template <typename Request>
        DBContext DataScope(const Request &request)
        {
            auto context = Connection(request);
            if (!request.file_id().empty())
                CheckId(request.file_id(), 32);
            if (!request.chat_session_id().empty())
                CheckId(request.chat_session_id());
            context.file = request.file_id();
            context.chat = request.chat_session_id();
            return context;
        }

        // 获取请求上下文信息，检查文件ID合法性，返回DBContext对象
        template <typename Request>
        DBContext FileScope(const Request &request)
        {
            auto context = Identity(request);
            CheckId(request.file_id(), 32);
            context.file = request.file_id();
            return context;
        }

        template <typename Request, typename Response, typename Work>
        void Reply(const char *method, const Request &request, Response &response, google::protobuf::Closure *done,
                   std::size_t response_limit, const std::string &connection_id, const std::string &file_id, Work work)
        {
            brpc::ClosureGuard guard(done);
            response.Clear();
            response.set_request_id(request.request_id());
            // 统一回传请求 ID、执行业务，再校验完整响应的序列化大小。
            auto error = ErrorCode::SUCCESS;
            std::string detail;
            try
            {
                CheckId(request.request_id());
                work();
                if (response.ByteSizeLong() > response_limit)
                    throw Chat2DataException(ErrorCode::DB_RESULT_LIMIT);
            }
            catch (const Chat2DataException &failure)
            {
                error = failure.Code();
                detail = failure.Description();
            }
            catch (const std::exception &)
            {
                error = ErrorCode::DB_BUSINESS_FAILED;
            }
            if (error != ErrorCode::SUCCESS)
            {
                // 局部转换失败时清除整次结果，日志只保留请求标识和错误码。
                response.Clear();
                response.set_request_id(request.request_id());
                response.set_error_code(static_cast<int>(error));
                response.set_error_msg(detail.empty() ? error2String(error) : detail);
                WRN("数据库 RPC {} 失败，请求 ID {}，连接 ID {}，文件 ID {}，错误码 {}",
                    method, request.request_id(), connection_id, file_id, static_cast<int>(error));
            }
            else
            {
                INF("数据库 RPC {} 完成，请求 ID {}，连接 ID {}，文件 ID {}，错误码 0",
                    method, request.request_id(), connection_id, file_id);
            }
        }

        PreparedParams ConvertParams(const chat2Data::ExecuteSQLRequest &request)
        {
            PreparedParams params;
            params.reserve(request.params_size());
            for (const auto &param : request.params())
            {
                switch (param.value_case())
                {
                case chat2Data::DatabaseSQLParam::kNullValue:
                    if (param.null_value() != chat2Data::DATABASE_NULL_VALUE)
                        throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
                    params.emplace_back(std::monostate{});
                    break;
                case chat2Data::DatabaseSQLParam::kIntValue:
                    params.emplace_back(param.int_value());
                    break;
                case chat2Data::DatabaseSQLParam::kDoubleValue:
                    if (!std::isfinite(param.double_value()))
                        throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
                    params.emplace_back(param.double_value());
                    break;
                case chat2Data::DatabaseSQLParam::kStringValue:
                    params.emplace_back(param.string_value());
                    break;
                case chat2Data::DatabaseSQLParam::kBoolValue:
                    params.emplace_back(param.bool_value());
                    break;
                case chat2Data::DatabaseSQLParam::VALUE_NOT_SET:
                    throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
                }
            }
            return params;
        }

        std::string CellText(const CellValue &value)
        {
            return std::visit([](const auto &item) -> std::string
                              {
                                using T = std::decay_t<decltype(item)>;
                                if constexpr (std::is_same_v<T, std::monostate>)// 为空
                                    return {};
                                else if constexpr (std::is_same_v<T, std::string>)// 字符串类型
                                    return Utils::ReplaceInvalidUtf8(item);
                                else if constexpr (std::is_same_v<T, Blob>) // blob类型
                                {
                                    if (item.empty())
                                        return {};
                                    if (item.size() > static_cast<std::size_t>(std::numeric_limits<int>::max() / 4))
                                        throw Chat2DataException(ErrorCode::DB_RESULT_LIMIT);
                                    const auto *bytes = reinterpret_cast<const char *>(item.data());
                                    return Utils::EncodeBase64({bytes, item.size()});
                                }
                                else // 数值类型，使用 std::to_chars 转换为字符串，避免浮点数精度问题
                                {
                                    char buffer[64];
                                    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), item);
                                    return std::string(buffer, result.ptr);
                                } }, value);
        }

        std::string CellType(const CellValue &value, std::string_view declared)
        {
            if (std::holds_alternative<std::monostate>(value))
                return "NULL";
            if (std::holds_alternative<Blob>(value))
                return "BLOB";
            if (std::holds_alternative<std::int64_t>(value))
                return "INTEGER";
            if (std::holds_alternative<std::uint64_t>(value))
                return "UNSIGNED INTEGER";
            if (std::holds_alternative<double>(value))
                return "DOUBLE";
            // 对于字符串类型，先检查声明类型是否为 DECIMAL、NUMERIC、DATE、DATETIME、TIME、TIMESTAMP 或 JSON，否则统一返回 TEXT。
            const auto type = Utils::ToAsciiLower(declared);
            if (type.compare(0, 7, "decimal") == 0 || type.compare(0, 7, "numeric") == 0)
                return "DECIMAL";
            if (SQLValidator::oneOf(declared, {"DATE", "DATETIME", "TIME", "TIMESTAMP", "JSON"}))
                return std::string(declared);
            return "TEXT";
        }

        // 根据表结构信息填充DatabaseTableSchema对象
        void Schema(const TableInfo &source, chat2Data::DatabaseTableSchema &target)
        {
            // 设置表名
            target.set_table_name(Utils::ReplaceInvalidUtf8(source.name));
            for (const auto &column : source.columns)
            {
                auto *output = target.add_column_info();
                // 设置列名、类型，是否可空、默认值、是否自增、声明长度等信息
                output->set_name(Utils::ReplaceInvalidUtf8(column.name));
                output->set_type(Utils::ReplaceInvalidUtf8(column.type));
                output->set_nullable(column.nullable);
                if (column.defaultValue)
                    output->set_default_value(Utils::ReplaceInvalidUtf8(*column.defaultValue));
                if (column.autoIncrement)
                    output->set_auto_increment(*column.autoIncrement);
                if (column.declaredLength)
                    output->set_declared_length(*column.declaredLength);
            }
            // 设置主键
            for (const auto &column : source.primaryKey)
                target.add_primary_key(Utils::ReplaceInvalidUtf8(column));
            // 设置索引
            for (const auto &index : source.indexes)
            {
                auto *output = target.add_indexes();
                output->set_name(Utils::ReplaceInvalidUtf8(index.name));
                output->set_unique(index.unique);
                for (const auto &column : index.columns)
                {
                    auto *part = output->add_columns();
                    if (column)
                        part->set_name(Utils::ReplaceInvalidUtf8(*column));
                }
            }
            // 设置表注释
            if (source.comment)
                target.set_comment(Utils::ReplaceInvalidUtf8(*source.comment));
        }

        template <typename Output>
        void Rows(const QueryResult &source, Output &target, std::size_t byte_limit)
        {
            // 先检查原值的体积，再进行 UTF-8 修复或 Base64 编码。
            std::size_t bytes = 0;
            for (const auto &row : source.rows)
            {
                auto *output = target.add_rows();
                for (std::size_t i = 0; i < row.size(); ++i)
                {
                    const auto declared = source.columnTypes.at(i).value_or("");
                    const auto &cell = row[i];
                    const auto remaining = byte_limit - bytes;
                    const auto *text = std::get_if<std::string>(&cell); // 获取字符串类型的指针
                    const auto *blob = std::get_if<Blob>(&cell);        // 获取二进制类型的指针
                    // 判断剩余字节数是否足够存储单元格文本值或二进制值的 Base64 编码，如果不足则抛出异常
                    if ((text && text->size() > remaining) || (blob && blob->size() > remaining / 4 * 3))
                        throw Chat2DataException(ErrorCode::DB_RESULT_LIMIT);
                    output->add_cells(CellText(cell)); // 添加单元格文本值
                    output->add_nulls(std::holds_alternative<std::monostate>(cell));
                    output->add_cell_types(CellType(cell, declared)); // 添加单元格类型
                    bytes += output->cells(i).size() + output->cell_types(i).size() + 4;
                    // 检查总字节数是否超过限制，如果超过则抛出异常
                    if (bytes > byte_limit)
                        throw Chat2DataException(ErrorCode::DB_RESULT_LIMIT);
                }
            }
        }

        template <typename Output>
        void Columns(const QueryResult &source, Output &target)
        {
            for (std::size_t i = 0; i < source.columnNames.size(); ++i)
            {
                // 添加列名和类型，若类型为空则根据首行非空值推断类型
                target.add_columns(Utils::ReplaceInvalidUtf8(source.columnNames[i]));
                auto type = source.columnTypes.at(i).value_or("");
                if (type.empty())
                {
                    for (const auto &row : source.rows)
                    {
                        if (!std::holds_alternative<std::monostate>(row[i]))
                        {
                            type = CellType(row[i], {});
                            break;
                        }
                    }
                }
                target.add_column_types(Utils::ReplaceInvalidUtf8(type));
            }
        }
    }

    DBServiceImpl::DBServiceImpl(DBBusiness &business) : _business(business)
    {
    }

    void DBServiceImpl::ConnectDatabase(google::protobuf::RpcController *, const chat2Data::ConnectDatabaseRequest *request,
                                        chat2Data::ConnectDatabaseResponse *response, google::protobuf::Closure *done)
    {
        std::string connection_id;
        Reply("ConnectDatabase", *request, *response, done, _business.ResponseLimit(),
              connection_id, request->database().sqlite_config().file_id(), [&]
              {
                auto context = Identity(*request);// 获取请求的上下文信息，包括请求ID、会话ID和用户ID
                const auto &config = request->database();
                if (config.type() == chat2Data::DATABASE_TYPE_MYSQL && config.has_mysql_config())
                {
                    const auto &value = config.mysql_config();
                    MySQLConfig mysql;
                    mysql.host = value.host();
                    mysql.port = value.port();
                    mysql.database = value.name();
                    mysql.username = value.username();
                    mysql.password = value.password();
                    mysql.charset = value.charset();
                    connection_id = _business.ConnectMySQL(context, std::move(mysql));// 打开 MySQL 连接并返回连接 ID
                }
                else if (config.type() == chat2Data::DATABASE_TYPE_SQLITE && config.has_sqlite_config())
                {
                    context.file = config.sqlite_config().file_id();
                    CheckId(context.file, 32);
                    // 打开 SQLite 连接并返回连接 ID
                    connection_id = _business.ConnectSQLite(context, config.sqlite_config().readonly());
                }
                else
                    throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
                response->mutable_result()->set_connection_id(connection_id); });
    }

    void DBServiceImpl::DisconnectDatabase(google::protobuf::RpcController *, const chat2Data::DisconnectDatabaseRequest *request,
                                           chat2Data::DisconnectDatabaseResponse *response, google::protobuf::Closure *done)
    {
        Reply("DisconnectDatabase", *request, *response, done, _business.ResponseLimit(),
              request->connection_id(), {}, [&]
              {
                // 先校验请求 ID、会话 ID、用户 ID 和连接 ID，再释放连接和清理副本
                const auto context = Connection(*request);
                _business.Connections().Disconnect(context.connection, context.user); });
    }

    void DBServiceImpl::ListTables(google::protobuf::RpcController *, const chat2Data::ListTablesRequest *request,
                                   chat2Data::ListTablesResponse *response, google::protobuf::Closure *done)
    {
        Reply("ListTables", *request, *response, done, _business.ResponseLimit(),
              request->connection_id(), {}, [&]
              {
                const auto tables = _business.ListTables(Connection(*request));
                auto *result = response->mutable_result();
                for (const auto &table : tables)
                    result->add_table_list(Utils::ReplaceInvalidUtf8(table)); });
    }

    void DBServiceImpl::GetTableData(google::protobuf::RpcController *, const chat2Data::GetTableDataRequest *request,
                                     chat2Data::GetTableDataResponse *response, google::protobuf::Closure *done)
    {
        Reply("GetTableData", *request, *response, done, _business.ResponseLimit(),
              request->connection_id(), request->file_id(), [&]
              {
                CheckId(request->table_name(), 1024);
                const auto page = _business.GetTableData(DataScope(*request), request->table_name(), request->force_original(),request->page_number(), request->page_size());
                auto *result = response->mutable_result();
                Schema(page.schema, *result->mutable_table_schema());// 填充表结构信息
                auto *data = result->mutable_table_data();
                data->set_total_rows(page.count);
                data->set_total_pages(page.pages);
                data->set_current_page(page.page);
                data->set_page_size(page.size);
                Rows(page.result, *data, _business.ResponseLimit()); }); // 填充表数据
    }

    void DBServiceImpl::GetConnTempTables(google::protobuf::RpcController *, const chat2Data::GetConnTempTablesRequest *request,
                                          chat2Data::GetConnTempTablesResponse *response, google::protobuf::Closure *done)
    {
        Reply("GetConnTempTables", *request, *response, done, _business.ResponseLimit(),
              request->connection_id(), request->file_id(), [&]
              {
                const auto tables = _business.GetConnTempTables(DataScope(*request));
                auto *result = response->mutable_result();
                for (const auto &table : tables)
                    result->add_temp_tables(Utils::ReplaceInvalidUtf8(table));
                result->set_has_modifications(!tables.empty()); });
    }

    void DBServiceImpl::GetTableStruct(google::protobuf::RpcController *, const chat2Data::GetTableStructRequest *request,
                                       chat2Data::GetTableStructResponse *response, google::protobuf::Closure *done)
    {
        Reply("GetTableStruct", *request, *response, done, _business.ResponseLimit(),
              request->connection_id(), request->file_id(), [&]
              {
                CheckId(request->table_name(), 1024);
                const auto schema = _business.GetTableStruct(DataScope(*request), request->table_name(), request->force_original(), response->mutable_result());
                Schema(schema, *response->mutable_result()->mutable_table_schema()); });
    }

    void DBServiceImpl::GetSampleData(google::protobuf::RpcController *, const chat2Data::GetSampleDataRequest *request,
                                      chat2Data::GetSampleDataResponse *response, google::protobuf::Closure *done)
    {
        Reply("GetSampleData", *request, *response, done, _business.ResponseLimit(),
              request->connection_id(), request->file_id(), [&]
              {
                  CheckId(request->table_name(), 1024);
                  const auto sample = _business.GetSampleData(DataScope(*request), request->table_name(), request->force_original(), request->limit());
                  auto *result = response->mutable_result();
                  Columns(sample, *result);                         // 填充列名和类型
                  Rows(sample, *result, _business.ResponseLimit()); // 填充行数据
              });
    }

    void DBServiceImpl::ExecuteSQL(google::protobuf::RpcController *, const chat2Data::ExecuteSQLRequest *request,
                                   chat2Data::ExecuteSQLResponse *response, google::protobuf::Closure *done)
    {
        Reply("ExecuteSQL", *request, *response, done, _business.ResponseLimit(),
              request->connection_id(), request->file_id(), [&]
              {
                  const auto execution = _business.ExecuteSQL(DataScope(*request), request->sql(), ConvertParams(*request));
                  auto *result = response->mutable_result();
                  result->set_is_query(execution.is_query);
                  result->set_affected_rows(execution.result.affectedRows);
                  Columns(execution.result, *result);                         // 填充列名和类型
                  Rows(execution.result, *result, _business.ResponseLimit()); // 填充行数据
              });
    }

    void DBServiceImpl::ImportExcelData(google::protobuf::RpcController *, const chat2Data::ImportExcelDataRequest *request,
                                        chat2Data::ImportExcelDataResponse *response, google::protobuf::Closure *done)
    {
        Reply("ImportExcelData", *request, *response, done, _business.ResponseLimit(),
              {}, request->file_id(), [&]
              {
                const auto sheets = _business.ImportExcel(FileScope(*request), request->fdfs_file_id(), request->worksheets());
                auto *result = response->mutable_result();
                for (const auto &sheet : sheets)
                {
                    auto *output = result->add_worksheets();
                    output->set_worksheet_name(sheet.worksheet);
                    output->set_table_name(sheet.table);
                    output->set_imported_rows(sheet.rows);
                } });
    }

    void DBServiceImpl::DropTableExcel(google::protobuf::RpcController *, const chat2Data::DropTableExcelRequest *request,
                                       chat2Data::DropTableExcelResponse *response, google::protobuf::Closure *done)
    {
        Reply("DropTableExcel", *request, *response, done, _business.ResponseLimit(),
              {}, request->file_id(), [&]
              { _business.DropExcel(FileScope(*request), request->fdfs_file_id()); });
    }

    void DBServiceImpl::ReleaseExcelSession(google::protobuf::RpcController *, const chat2Data::ReleaseExcelSessionRequest *request,
                                            chat2Data::ReleaseExcelSessionResponse *response, google::protobuf::Closure *done)
    {
        Reply("ReleaseExcelSession", *request, *response, done, _business.ResponseLimit(),
              {}, request->file_id(), [&]
              {
                  // 重启恢复时沿用业务会话记录中的身份和文件关联。
                  CheckId(request->user_id(), 32);
                  CheckId(request->file_id(), 32);
                  CheckId(request->chat_session_id());
                  _business.ReleaseExcelSession(request->user_id(), request->file_id(), request->chat_session_id());
              });
    }

    void DBServiceImpl::DeleteUserAllConn(google::protobuf::RpcController *, const chat2Data::DeleteUserAllConnRequest *request,
                                          chat2Data::DeleteUserAllConnResponse *response, google::protobuf::Closure *done)
    {
        Reply("DeleteUserAllConn", *request, *response, done, _business.ResponseLimit(),
              {}, {}, [&]
              {
                CheckId(request->user_id(), 32);
                if (!request->session_id().empty())
                    CheckId(request->session_id());
                _business.Connections().DeleteUser(request->user_id(), request->session_id()); });
    }

    void DBServiceImpl::IsSQLiteFileInUse(google::protobuf::RpcController *, const chat2Data::IsSQLiteFileInUseRequest *request,
                                          chat2Data::IsSQLiteFileInUseResponse *response, google::protobuf::Closure *done)
    {
        Reply("IsSQLiteFileInUse", *request, *response, done, _business.ResponseLimit(), {}, request->file_id(), [&]
              {
                CheckId(request->file_id(), 32);
                // 直接读取连接管理器的占用状态，覆盖建连、就绪和清理三个阶段
                response->mutable_result()->set_in_use(_business.Connections().IsSQLiteInUse(request->file_id())); });
    }

    DBFileDependencies MakeDBFileDependencies(std::shared_ptr<odb::database> metadata, std::shared_ptr<SvcChannels> channels, std::string file_service, int timeout_ms)
    {
        // 文件元数据读取和清表共享固定的 ODB 库，原件定位通过已发现的 FileService。
        DBFileDependencies dependencies;
        // 设置元数据和工作簿映射的读取函数
        dependencies.read = [metadata](const std::string &id) -> std::optional<DBFile>
        {
            using FileQuery = odb::query<FileInfoEntity>;
            using WorksheetQuery = odb::query<WorksheetEntity>;
            // 在一次短事务内读取文件和按工作簿排序的映射。
            odb::transaction transaction(metadata->begin());
            auto file = metadata->query_one<FileInfoEntity>(FileQuery::fileId == id);
            if (!file)
            {
                transaction.commit();
                return std::nullopt;
            }
            DBFile result{*file, {}};
            // 按工作簿 ID 升序返回映射表，保证导入时的顺序一致
            auto rows = metadata->query<WorksheetEntity>((WorksheetQuery::fileId == id) + "ORDER BY id");
            for (const auto &row : rows)
                result.tables.push_back(row.tableName);
            transaction.commit();
            return result;
        };
        // 设置获取 FastDFS ID 的定位函数，先通过 SvcChannels 获取文件子服务的 RPC 信道，再发送 GetSQLiteFile 请求
        dependencies.locate_sqlite = [channels = std::move(channels), file_service = std::move(file_service), timeout_ms](const std::string &request_id, const std::string &session, const std::string &user, const std::string &file)
        {
            const auto channel = channels->getNode(file_service);
            if (!channel)
            {
                WRN("文件服务暂无可用节点，请求 ID {}，文件 ID {}", request_id, file);
                throw Chat2DataException(ErrorCode::DB_DEPENDENCY_FAILED);
            }
            // 获取文件子服务node，并发送RPC请求获取 SQLite文件 的 FastDFS ID
            chat2Data::GetSQLiteFileRequest request;
            request.set_request_id(request_id);
            request.set_session_id(session);
            request.set_user_id(user);
            request.set_file_id(file);
            chat2Data::GetSQLiteFileResponse response;
            brpc::Controller controller;
            controller.set_timeout_ms(timeout_ms);
            controller.set_max_retry(0); // 不设置重试
            chat2Data::FileService_Stub(channel.get()).GetSQLiteFile(&controller, &request, &response, nullptr);
            // 先核对传输状态和请求 ID，再检查文件服务的业务结果。
            if (controller.Failed())
            {
                WRN("调用文件服务 GetSQLiteFile 失败，请求 ID {}，文件 ID {}，RPC 错误码 {}",
                    request_id, file, controller.ErrorCode());
                throw Chat2DataException(ErrorCode::DB_DEPENDENCY_FAILED);
            }
            if (response.request_id() != request_id)
            {
                WRN("文件服务响应请求 ID 校验失败，请求 ID {}，文件 ID {}", request_id, file);
                throw Chat2DataException(ErrorCode::DB_DEPENDENCY_FAILED);
            }
            if (response.error_code() != 0)
            {
                WRN("文件服务定位 SQLite 原件失败，请求 ID {}，文件 ID {}，下游错误码 {}",
                    request_id, file, response.error_code());
                throw Chat2DataException(ErrorCode::DB_FILE_UNAVAILABLE);
            }
            if (!response.has_result())
            {
                WRN("文件服务定位结果缺失，请求 ID {}，文件 ID {}", request_id, file);
                throw Chat2DataException(ErrorCode::DB_FILE_UNAVAILABLE);
            }
            return response.result().fdfs_file_id();
        };
        // 设置下载函数，直接使用 BreezeFDFS 的下载到内存缓冲区函数
        dependencies.download = Breezefdfs::FDFSClient::download_to_buff;
        // 设置删除函数
        dependencies.drop_excel_table = [metadata](const std::string &table)
        {
            // 只有本服务清单登记的物理表名可进入固定 DDL，通用驱动拒绝 DROP。
            if (!DBManifest::IsTableName(table))
                throw Chat2DataException(ErrorCode::DB_CLEANUP_FAILED);
            odb::transaction transaction(metadata->begin());
            metadata->execute("DROP TABLE IF EXISTS `" + table + "`");
            transaction.commit();
        };
        return dependencies;
    }
}

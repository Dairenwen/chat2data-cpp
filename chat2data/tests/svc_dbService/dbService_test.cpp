#include "databaseFactory.hpp"
#include "databaseFlags.hpp"
#include "dbBusiness.hpp"
#include "dbServiceImpl.hpp"
#include "utils.hpp"
#include "fileInfoEntity-odb.hxx"
#include "worksheetEntity-odb.hxx"

#include <brpc/channel.h>
#include <brpc/server.h>
#include <gflags/gflags.h>
#include <gtest/gtest.h>
#include <odb/mysql/database.hxx>
#include <sqlite3.h>

#include <algorithm>
#include <fstream>
#include <future>
#include <iterator>
#include <utility>

namespace chat2data
{
    namespace
    {
        constexpr char kSource[] = "group1/M00/00/00/workbook.xlsx";

        template <typename Work>
        ErrorCode ErrorFrom(Work work)
        {
            try
            {
                work();
                return ErrorCode::SUCCESS;
            }
            catch (const Chat2DataException &error)
            {
                return error.Code();
            }
        }

        class StubExcelDriver final : public IDatabase
        {
        public:
            DriverStatus connect() override { return {}; }
            DriverStatus disconnect() override { return {}; }
            DriverStatus ping() override { return {}; }
            MetadataResult<std::vector<std::string>> listTables() override { return {}; }
            MetadataResult<TableInfo> getTableStruct(std::string_view) override { return {}; }
            QueryResult executeQuery(std::string_view, const PreparedParams &) override { return {}; }
            QueryResult executeModify(std::string_view, const PreparedParams &) override { return {}; }
            DriverStatus beginTransaction() override { return {}; }
            DriverStatus commit() override { return {}; }
            DriverStatus rollback() override { return {}; }
            std::string quoteIdentifier(std::string_view name) const override { return std::string(name); }
            std::string convertExcelTypeToSql(std::string_view type) const override { return std::string(type); }
        };

        class DBTestDirectory : public testing::Test
        {
        protected:
            void SetUp() override
            {
                directory = std::filesystem::temp_directory_path() / ("chat2data-db-test-" + Utils::GenerateSecureId());
                std::filesystem::create_directory(directory);
            }

            void TearDown() override
            {
                business.reset();
                std::filesystem::remove_all(directory);
            }

            std::filesystem::path directory;
            std::unique_ptr<DBBusiness> business;
        };

        class DBSQLite : public DBTestDirectory
        {
        protected:
            void SetUp() override
            {
                DBTestDirectory::SetUp();
                const auto path = directory / "source.db";
                sqlite3 *raw = nullptr;
                const auto opened = sqlite3_open(path.c_str(), &raw);
                std::unique_ptr<sqlite3, decltype(&sqlite3_close)> fixture(raw, sqlite3_close);
                ASSERT_EQ(SQLITE_OK, opened);
                ASSERT_EQ(SQLITE_OK, sqlite3_exec(raw,
                                                  "CREATE TABLE items(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT UNIQUE, extra BLOB);"
                                                  "CREATE UNIQUE INDEX unique_extra ON items(extra) WHERE extra IS NOT NULL;"
                                                  "INSERT INTO items VALUES(1,'one',x'00FF'),(2,'two',NULL),(3,'three',x'');"
                                                  "INSERT INTO items(id,name) VALUES(20,'erased'); DELETE FROM items WHERE id=20;"
                                                  "CREATE TABLE products(id INTEGER PRIMARY KEY, name TEXT);"
                                                  "INSERT INTO products VALUES(1,'cup'),(2,'pen');"
                                                  "CREATE TABLE sales(id INTEGER PRIMARY KEY, product_id INTEGER NOT NULL, quantity INTEGER, sale_date DATE, FOREIGN KEY(product_id) REFERENCES products(id));"
                                                  "INSERT INTO sales VALUES(1,1,2,'2026-12-01');"
                                                  "CREATE TABLE empty(value TEXT); CREATE TABLE private_data(value TEXT);"
                                                  "INSERT INTO private_data VALUES(CAST(x'FF41' AS TEXT))",
                                                  nullptr, nullptr, nullptr));
                fixture.reset();
                std::ifstream input(path, std::ios::binary);
                bytes.assign(std::istreambuf_iterator<char>(input), {});

                DBFileDependencies files;
                files.locate_sqlite = [this](const std::string &request, const std::string &session,
                                             const std::string &user, const std::string &file)
                {
                    EXPECT_EQ("request", request);
                    EXPECT_EQ(identity.session, session);
                    EXPECT_EQ("owner", user);
                    EXPECT_EQ("sqlite-file", file);
                    EXPECT_TRUE(business->Connections().IsSQLiteInUse(file));
                    if (locate)
                        locate();
                    return std::string("group1/M00/00/00/source.db");
                };
                files.download = [this](const auto &, std::string &body)
                {
                    body = bytes;
                    return true;
                };
                DBLimits limits;
                limits.query_rows = 2;
                limits.write_rows = 2;
                business = std::make_unique<DBBusiness>([this](const DBConfig &config) -> std::unique_ptr<IDatabase>
                                                        {
                    if (config.getType() == DBType::MYSQL)
                        return std::make_unique<StubExcelDriver>();
                    return factory.createDatabase(config); }, files, directory / "state", "test-node", MySQLConfig{}, 100, limits);
                business->Recover();
            }

            DBContext Connect(bool readonly = false)
            {
                auto context = identity;
                context.connection = business->ConnectSQLite(context, readonly);
                context.file.clear();
                return context;
            }

            DBContext identity{"request", "session", "owner", {}, "sqlite-file", {}};
            DatabaseFactory factory;
            std::string bytes;
            std::function<void()> locate;
        };

        TEST_F(DBSQLite, OccupancyAndInFlightDisconnect)
        {
            // 原件定位期间已经登记占用。断开等待持锁请求完成才删除本地副本。
            std::promise<void> reached, resume;
            auto release = resume.get_future();
            locate = [&]
            { reached.set_value(); release.wait(); };
            auto opening = std::async(std::launch::async, [&]
                                      { return Connect(); });
            reached.get_future().wait();
            EXPECT_TRUE(business->Connections().IsSQLiteInUse(identity.file));
            resume.set_value();
            const auto context = opening.get();
            std::future<void> closing;
            {
                auto lease = business->Connections().Acquire(context.connection, context.user);
                const auto local = lease->directory;
                closing = std::async(std::launch::async, [&]
                                     { business->Connections().Disconnect(context.connection, context.user); });
                EXPECT_EQ(std::future_status::timeout, closing.wait_for(std::chrono::milliseconds(30)));
                EXPECT_TRUE(std::filesystem::exists(local));
                EXPECT_TRUE(business->Connections().IsSQLiteInUse(identity.file));
            }
            closing.get();
            EXPECT_FALSE(business->Connections().IsSQLiteInUse(identity.file));
            EXPECT_TRUE(std::filesystem::is_empty(directory / "state" / "sqlite"));

            locate = {};
            bytes.clear();
            EXPECT_EQ(ErrorCode::DB_SQLITE_DOWNLOAD_FAILED, ErrorFrom([&]
                                                                      { Connect(); }));
            EXPECT_FALSE(business->Connections().IsSQLiteInUse(identity.file));
        }

        TEST_F(DBSQLite, LogoutCleansOnlyTheSelectedSession)
        {
            // 同一用户在两个会话中打开同一个文件，并在第一个会话建立工作副本。
            const auto first = Connect();
            business->ExecuteSQL(first, "UPDATE items SET name='changed' WHERE id=1", {});
            identity.session = "other-session";
            const auto second = Connect(true);
            const auto first_directory = business->Connections().Acquire(first.connection, first.user)->directory;
            const auto second_directory = business->Connections().Acquire(second.connection, second.user)->directory;

            DBServiceImpl service(*business);
            chat2Data::DeleteUserAllConnRequest request;
            request.set_request_id("logout");
            request.set_user_id(first.user);
            request.set_session_id(first.session);
            chat2Data::DeleteUserAllConnResponse response;
            service.DeleteUserAllConn(nullptr, &request, &response, nullptr);
            ASSERT_EQ(0, response.error_code()) << response.error_msg();
            EXPECT_FALSE(std::filesystem::exists(first_directory));
            EXPECT_EQ(ErrorCode::DB_CONNECTION_UNAVAILABLE, ErrorFrom([&] { business->ListTables(first); }));
            EXPECT_TRUE(std::filesystem::exists(second_directory));
            EXPECT_TRUE(business->Connections().IsSQLiteInUse(identity.file));
            EXPECT_FALSE(business->ListTables(second).empty());

            // 留空仍按用户回收。最后一个连接关闭后，释放文件占用。
            request.clear_session_id();
            service.DeleteUserAllConn(nullptr, &request, &response, nullptr);
            ASSERT_EQ(0, response.error_code()) << response.error_msg();
            EXPECT_FALSE(business->Connections().IsSQLiteInUse(identity.file));
            EXPECT_TRUE(std::filesystem::is_empty(directory / "state" / "sqlite"));
        }

        TEST_F(DBSQLite, BackupConstraintsIsolationAndRollback)
        {
            const auto context = Connect();
            const auto other = Connect(true);
            auto unauthorized = context;
            unauthorized.user = "other";
            EXPECT_EQ(ErrorCode::DB_CONNECTION_UNAVAILABLE, ErrorFrom([&]
                                                                      { business->ListTables(unauthorized); }));
            EXPECT_EQ(ErrorCode::DB_READONLY, ErrorFrom([&]
                                                        { business->ExecuteSQL(other, "UPDATE items SET name='closed' WHERE id=1", {}); }));
            EXPECT_EQ(ErrorCode::DB_RESULT_LIMIT, ErrorFrom([&]
                                                            { business->ExecuteSQL(context, "SELECT name FROM items", {}); }));
            EXPECT_EQ(ErrorCode::DB_RESULT_LIMIT, ErrorFrom([&]
                                                            { business->ExecuteSQL(context, "UPDATE items SET name=name WHERE id>0", {}); }));
            EXPECT_TRUE(business->GetConnTempTables(context).empty());

            EXPECT_EQ(1U, business->ExecuteSQL(context, "UPDATE items SET name=? WHERE id=1", {std::string("changed")})
                              .result.affectedRows);
            EXPECT_EQ(ErrorCode::DB_SQL_FAILED, ErrorFrom([&]
                                                          { business->ExecuteSQL(context, "UPDATE items SET name='two' WHERE id=1", {}); }));
            business->ExecuteSQL(context, "UPDATE items SET extra=? WHERE id=1", {std::string("unique value")});
            EXPECT_EQ(ErrorCode::DB_SQL_FAILED, ErrorFrom([&]
                                                          { business->ExecuteSQL(context, "UPDATE items SET extra=? WHERE id=2", {std::string("unique value")}); }));
            EXPECT_EQ(1U, business->ExecuteSQL(context, "INSERT INTO items (name) VALUES (?)", {std::string("new")})
                              .result.affectedRows);
            const auto selected = business->ExecuteSQL(context,
                                                       "SELECT x.id, x.name AS item_name FROM items AS x WHERE x.id=? OR x.id=? ORDER BY x.id;",
                                                       {std::int64_t{1}, std::int64_t{21}});
            ASSERT_EQ(2U, selected.result.rows.size());
            EXPECT_EQ("changed", std::get<std::string>(selected.result.rows[0][1]));
            EXPECT_EQ("new", std::get<std::string>(selected.result.rows[1][1]));
            EXPECT_EQ("one", std::get<std::string>(business->GetTableData(context, "items", true, 1, 1).result.rows[0][1]));
            EXPECT_EQ("one", std::get<std::string>(business->GetTableData(other, "items", false, 1, 1).result.rows[0][1]));
            // 工作副本改写表名及其限定词，字符串字面值里的同名文本保持原样。
            const auto literal = business->ExecuteSQL(context,
                                                      "SELECT '中文 items; 原文', items.name FROM /* items */ items WHERE items.id=1; -- items", {});
            ASSERT_EQ(1U, literal.result.rows.size());
            EXPECT_EQ("中文 items; 原文", std::get<std::string>(literal.result.rows[0][0]));
            EXPECT_EQ("changed", std::get<std::string>(literal.result.rows[0][1]));
            EXPECT_EQ(std::vector<std::string>{"items"}, business->GetConnTempTables(context));
            EXPECT_EQ(ErrorCode::DB_SQL_REJECTED, ErrorFrom([&]
                                                            { business->ExecuteSQL(context, "SELECT name FROM items WHERE id IN (SELECT value FROM private_data)", {}); }));
            EXPECT_EQ(ErrorCode::DB_SQL_REJECTED, ErrorFrom([&]
                                                            { business->ExecuteSQL(context, "SELECT missing FROM items", {}); }));
            business->Connections().DeleteUser(context.user);
            EXPECT_FALSE(business->Connections().IsSQLiteInUse(identity.file));
        }

        TEST_F(DBSQLite, ForeignKeyBatchIsAtomicAndIsolated)
        {
            const auto context = Connect();
            chat2Data::GetTableStructResult planning;
            business->GetTableStruct(context, "sales", false, &planning);
            ASSERT_EQ(1, planning.references_size());
            const auto &field = planning.references(0);
            EXPECT_EQ("product_id", field.column());
            EXPECT_EQ("products", field.parent_table());
            EXPECT_EQ("id", field.parent_column());
            EXPECT_TRUE(field.complete());
            ASSERT_EQ(2, field.keys_size());
            EXPECT_EQ(1, planning.row_count());
            const auto run = [&](const std::string &sql) { return business->ExecuteSQL(context, sql, {}); };
            EXPECT_EQ(2U, run("INSERT INTO sales (id,product_id,quantity,sale_date) VALUES (2,1,4,'2026-12-06'),(3,2,5,'2026-12-07')").result.affectedRows);
            try
            {
                run("INSERT INTO sales (id,product_id) VALUES (4,1),(5,99)");
                FAIL() << "外键无效时应回滚整批";
            }
            catch (const Chat2DataException &failure)
            {
                EXPECT_EQ(ErrorCode::DB_SQL_FAILED, failure.Code());
                EXPECT_EQ(ErrorDetail::ForeignKey, knownDetail(failure.Description()));
            }
            EXPECT_EQ(3, std::get<std::int64_t>(run("SELECT COUNT(*) FROM sales").result.rows[0][0]));
            planning.Clear();
            business->GetTableStruct(context, "sales", false, &planning);
            EXPECT_EQ(3, planning.row_count());
            ASSERT_EQ(1, planning.references_size());
            EXPECT_EQ(2, planning.references(0).keys_size());
            EXPECT_EQ(1U, business->GetTableData(context, "sales", true, 1, 2).result.rows.size());
            EXPECT_EQ(1U, run("UPDATE sales SET product_id=2 WHERE id=1").result.affectedRows);
            EXPECT_EQ(1U, run("DELETE FROM sales WHERE id=3").result.affectedRows);
            EXPECT_EQ(std::vector<std::string>{"sales"}, business->GetConnTempTables(context));
            business->Connections().DeleteUser(context.user);
            EXPECT_EQ(1U, business->GetTableData(Connect(), "sales", false, 1, 2).result.rows.size());
        }

        TEST_F(DBSQLite, TableNamesUseSQLiteCaseRules)
        {
            const auto context = Connect();

            // 查询和修改可以使用不同大小写，仍然访问同一张表和同一个副本。
            EXPECT_EQ("items", business->GetTableStruct(context, "ITEMS", true).name);
            EXPECT_EQ(1U, business->ExecuteSQL(context, "UPDATE ITEMS SET name=? WHERE id=1", {std::string("renamed")}).result.affectedRows);
            const auto sample = business->GetSampleData(context, "Items", false, 1);
            ASSERT_EQ(1U, sample.rows.size());
            EXPECT_EQ("renamed", std::get<std::string>(sample.rows.front()[1]));
            const auto page = business->GetTableData(context, "ITEMS", true, 1, 1);
            ASSERT_EQ(1U, page.result.rows.size());
            EXPECT_EQ("one", std::get<std::string>(page.result.rows.front()[1]));
            EXPECT_EQ(std::vector<std::string>{"items"}, business->GetConnTempTables(context));
        }

        TEST_F(DBSQLite, RpcPreviewAndResultErrors)
        {
            DBServiceImpl service(*business);
            brpc::Server server;
            brpc::ServerOptions server_options;
            server_options.has_builtin_services = false;
            ASSERT_EQ(0, server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE));
            ASSERT_EQ(0, server.Start("127.0.0.1:0", &server_options));
            brpc::Channel channel;
            brpc::ChannelOptions options;
            options.max_retry = 0;
            ASSERT_EQ(0, channel.Init(server.listen_address(), &options));
            chat2Data::DatabaseService_Stub stub(&channel);

            // 通过真实 brpc 信道建立 SQLite 连接，验证协议配置与可信身份的映射。
            auto context = identity;
            chat2Data::ConnectDatabaseRequest connect;
            connect.set_request_id(context.request);
            connect.set_session_id(context.session);
            connect.set_user_id(context.user);
            connect.mutable_database()->set_type(chat2Data::DATABASE_TYPE_SQLITE);
            connect.mutable_database()->mutable_sqlite_config()->set_file_id(context.file);
            chat2Data::ConnectDatabaseResponse connected;
            brpc::Controller connect_controller;
            stub.ConnectDatabase(&connect_controller, &connect, &connected, nullptr);
            ASSERT_FALSE(connect_controller.Failed()) << connect_controller.ErrorText();
            ASSERT_EQ(0, connected.error_code()) << connected.error_msg();
            ASSERT_TRUE(connected.has_result());
            context.connection = connected.result().connection_id();

            chat2Data::GetTableDataRequest request;
            request.set_request_id(context.request);
            request.set_session_id(context.session);
            request.set_user_id(context.user);
            request.set_connection_id(context.connection);
            request.set_table_name("items");
            request.set_page_size(1);
            const auto preview = [&](unsigned page, int expected)
            {
                request.set_page_number(page);
                chat2Data::GetTableDataResponse response;
                brpc::Controller controller;
                stub.GetTableData(&controller, &request, &response, nullptr);
                EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
                EXPECT_EQ(request.request_id(), response.request_id());
                EXPECT_EQ(expected, response.error_code()) << response.error_msg();
                return response;
            };
            const auto first = preview(0, 0);
            ASSERT_TRUE(first.has_result());
            EXPECT_EQ(3U, first.result().table_data().total_rows());
            EXPECT_EQ("AP8=", first.result().table_data().rows(0).cells(2));
            EXPECT_EQ("BLOB", first.result().table_data().rows(0).cell_types(2));
            EXPECT_TRUE(preview(2, 0).result().table_data().rows(0).nulls(2));
            const auto bad = preview(4, static_cast<int>(ErrorCode::DB_INVALID_INPUT));
            EXPECT_FALSE(bad.has_result());

            request.set_table_name("empty");
            const auto empty = preview(0, 0);
            EXPECT_EQ(1U, empty.result().table_data().total_pages());
            EXPECT_EQ(0, empty.result().table_data().rows_size());
            EXPECT_EQ(1, empty.result().table_schema().column_info_size());

            // SQLite TEXT 可能包含无效 UTF-8，RPC 用替换字符修复并保留后续有效字节。
            request.set_table_name("private_data");
            const auto repaired = preview(0, 0);
            ASSERT_TRUE(repaired.has_result());
            EXPECT_EQ("�A", repaired.result().table_data().rows(0).cells(0));
            server.Stop(0);
            server.Join();
        }

        class DBMySQL : public DBTestDirectory
        {
        protected:
            static void Execute(odb::database &database, const std::string &sql)
            {
                odb::transaction transaction(database.begin());
                database.execute(sql);
                transaction.commit();
            }

            std::shared_ptr<odb::database> Open(const std::string &schema)
            {
                return std::make_shared<odb::mysql::database>(config.username, config.password, schema, config.host,
                                                              config.port, nullptr, config.charset);
            }

            void SetUp() override
            {
                DBTestDirectory::SetUp();
                config = MySQLConfigFromFlags();
                config.database = "db_svc_test_" + Utils::GenerateSecureId();
                admin = Open("");
                Execute(*admin, "CREATE DATABASE `" + config.database + "` DEFAULT CHARACTER SET utf8mb4");
                created = true;
                metadata = Open(config.database);
                std::ifstream schema(DB_FILE_SCHEMA);
                ASSERT_TRUE(schema);
                std::string statement;
                while (std::getline(schema, statement, ';'))
                {
                    if (!Utils::TrimAsciiWhitespace(statement).empty())
                        Execute(*metadata, statement);
                }
                files = MakeDBFileDependencies(metadata, {}, "", 1000);
                Start();
            }

            void TearDown() override
            {
                business.reset();
                files = {};
                metadata.reset();
                if (created)
                    Execute(*admin, "DROP DATABASE `" + config.database + "`");
                DBTestDirectory::TearDown();
            }

            void Start()
            {
                business = std::make_unique<DBBusiness>([this](const DBConfig &incoming)
                                                        { return factory.createDatabase(incoming); }, files, directory / "state", "test-node", config, 100, DBLimits{});
                business->Recover();
            }

            void SaveFile(const std::string &status, const std::vector<ExcelSheetRecord> &sheets = {})
            {
                odb::transaction transaction(metadata->begin());
                file.status = status;
                if (file.id == 0)
                {
                    file.fileId = context.file;
                    file.userId = context.user;
                    file.fileName = "book.xlsx";
                    file.fileExt = "xlsx";
                    file.fdfsFileId = kSource;
                    metadata->persist(file);
                }
                else
                    metadata->update(file);
                for (const auto &sheet : sheets)
                {
                    WorksheetEntity mapping;
                    mapping.fileId = file.fileId;
                    mapping.worksheetName = sheet.worksheet;
                    mapping.tableName = sheet.table;
                    metadata->persist(mapping);
                }
                transaction.commit();
            }

            google::protobuf::RepeatedPtrField<chat2Data::WorksheetData> Workbook()
            {
                google::protobuf::RepeatedPtrField<chat2Data::WorksheetData> sheets;
                auto *sheet = sheets.Add();
                sheet->set_name("原始工作表");
                auto *id = sheet->add_columns();
                id->set_name("id");
                id->set_type("BIGINT");
                auto *internal = sheet->add_columns();
                internal->set_name("_c2d_row");
                internal->set_type("TEXT");
                sheet->set_total_cols(2);
                sheet->set_total_rows(4);
                const auto append = [&](const char *value, const char *type, const char *text, const char *text_type)
                {
                    auto *row = sheet->add_rows();
                    auto *cell = row->add_cells();
                    cell->set_value(value);
                    cell->set_type(type);
                    auto *label = row->add_cells();
                    label->set_value(text);
                    label->set_type(text_type);
                };
                append("9", "Integer", "NULL", "String");
                append("001", "String", "", "Empty");
                append("#DIV/0!", "Error", "", "String");

                auto *header = sheets.Add();
                header->set_name("只有表头");
                header->mutable_columns()->Add()->CopyFrom(*id);
                header->set_total_cols(1);
                header->set_total_rows(1);
                return sheets;
            }

            DBContext context{"request", "session", "owner", DBConnMgr::kExcelConnection, "workbook-1", "chat1"};
            DatabaseFactory factory;
            DBFileDependencies files;
            FileInfoEntity file;
            MySQLConfig config;
            std::shared_ptr<odb::database> admin, metadata;
            bool created = false;
        };

        TEST_F(DBMySQL, OrdinaryConnectionReadsAndWritesItsOwnCopy)
        {
            Execute(*metadata, "CREATE TABLE orders (id INT AUTO_INCREMENT PRIMARY KEY,"
                               " sku VARCHAR(32) NOT NULL UNIQUE, quantity INT NOT NULL) ENGINE=InnoDB");
            Execute(*metadata, "INSERT INTO orders (sku, quantity) VALUES ('A', 4), ('B', 8)");
            DBContext first = context;
            first.file.clear();
            first.chat.clear();
            first.connection = business->ConnectMySQL(first, config);
            auto second = first;
            second.session = "other-session";
            second.connection = business->ConnectMySQL(second, config);

            EXPECT_EQ(std::vector<std::string>{"orders"}, business->ListTables(first));
            EXPECT_EQ(std::vector<std::string>{"id"}, business->GetTableStruct(first, "orders", true).primaryKey);
            const auto first_page = business->GetTableData(first, "orders", true, 2, 1);
            ASSERT_EQ(1U, first_page.result.rows.size());
            EXPECT_EQ("B", std::get<std::string>(first_page.result.rows.front()[1]));

            // 业务筛选没有匹配行时，页面不应提示存在修改。
            EXPECT_EQ(0U, business->ExecuteSQL(first, "DELETE FROM orders WHERE sku=?", {std::string("C")})
                              .result.affectedRows);
            EXPECT_TRUE(business->GetConnTempTables(first).empty());

            EXPECT_EQ(1U, business->ExecuteSQL(first, "INSERT INTO orders (sku, quantity) VALUES (?, ?)",
                                               {std::string("C"), std::int64_t{12}})
                              .result.affectedRows);
            EXPECT_EQ(2U, business->ExecuteSQL(first, "REPLACE INTO orders (id, sku, quantity) VALUES (1, 'A', 6)", {})
                              .result.affectedRows);
            EXPECT_EQ(1U, business->ExecuteSQL(first, "DELETE FROM orders WHERE sku='B'", {}).result.affectedRows);
            EXPECT_EQ(std::vector<std::string>{"orders"}, business->GetConnTempTables(first));

            const auto modified = business->GetSampleData(first, "orders", false, 2);
            ASSERT_EQ(2U, modified.rows.size());
            EXPECT_EQ(6, std::get<std::int64_t>(modified.rows.front()[2]));
            EXPECT_EQ("C", std::get<std::string>(modified.rows.back()[1]));
            const auto original = business->GetSampleData(second, "orders", false, 2);
            ASSERT_EQ(2U, original.rows.size());
            EXPECT_EQ(4, std::get<std::int64_t>(original.rows.front()[2]));
            EXPECT_EQ("B", std::get<std::string>(original.rows.back()[1]));

            business->Connections().DeleteUser(first.user, first.session);
            EXPECT_EQ(ErrorCode::DB_CONNECTION_UNAVAILABLE, ErrorFrom([&]
                                                                      { business->ListTables(first); }));
            EXPECT_EQ(std::vector<std::string>{"orders"}, business->ListTables(second));
        }

        TEST_F(DBMySQL, ImportPreviewChatIsolationAndDrop)
        {
            SaveFile("uploading");
            const auto sheets = Workbook();
            const auto imported = business->ImportExcel(context, kSource, sheets);
            ASSERT_EQ(2U, imported.size());
            EXPECT_EQ("只有表头", imported[1].worksheet);
            EXPECT_EQ(0U, imported[1].rows);
            EXPECT_EQ(imported[0].table, business->ImportExcel(context, kSource, sheets)[0].table);
            SaveFile("ready", imported);
            // 正常重启后，已就绪的工作簿仍可预览和继续分析。
            business.reset();
            Start();
            const auto &table = imported[0].table;
            DBPage data;
            ASSERT_NO_THROW(data = business->GetTableData(context, table, true, 1, 3));
            ASSERT_EQ(3U, data.count);
            ASSERT_EQ(2U, data.schema.columns.size());
            EXPECT_EQ("9", std::get<std::string>(data.result.rows[0][0]));
            EXPECT_EQ("001", std::get<std::string>(data.result.rows[1][0]));
            EXPECT_EQ("NULL", std::get<std::string>(data.result.rows[0][1]));
            EXPECT_TRUE(std::holds_alternative<std::monostate>(data.result.rows[1][1]));
            EXPECT_EQ("", std::get<std::string>(data.result.rows[2][1]));
            EXPECT_EQ(0U, business->GetTableData(context, imported[1].table, true, 1, 1).count);
            const auto quoted = "`" + table + "`";
            EXPECT_EQ(ErrorCode::DB_SQL_REJECTED, ErrorFrom([&]
                                                            { business->ExecuteSQL(context, "SELECT `_c2d_row_2` FROM " + quoted, {}); }));
            DBExecution execution;
            ASSERT_NO_THROW(execution = business->ExecuteSQL(context, "UPDATE " + quoted + " SET id=? WHERE id=?",
                                                             {std::string("changed"), std::string("001")}));
            EXPECT_EQ(1U, execution.result.affectedRows);
            auto chat2 = context;
            chat2.chat = "chat2";
            EXPECT_TRUE(business->GetConnTempTables(chat2).empty());
            EXPECT_EQ("001", std::get<std::string>(business->GetTableData(chat2, table, false, 2, 1).result.rows[0][0]));
            EXPECT_EQ("changed", std::get<std::string>(business->GetTableData(context, table, false, 2, 1).result.rows[0][0]));

            SaveFile("deleting");
            business->DropExcel(context, kSource);
            business->DropExcel(context, kSource);
            EXPECT_EQ(ErrorCode::DB_IMPORT_SEALED, ErrorFrom([&]
                                                             { business->ImportExcel(context, kSource, sheets); }));
            auto database = factory.createDatabase(config);
            ASSERT_TRUE(database->connect());
            const auto tables = database->listTables();
            ASSERT_TRUE(tables);
            EXPECT_EQ(tables.value.end(), std::find(tables.value.begin(), tables.value.end(), table));
        }

        // 同一文件在两个会话里分别修改。释放其中一个会话的所有工作表副本，保留另一个会话和原表。
        TEST_F(DBMySQL, ReleaseExcelSessionKeepsOtherCopiesAndOriginals)
        {
            SaveFile("uploading");
            const auto sheets = business->ImportExcel(context, kSource, Workbook());
            SaveFile("ready", sheets);
            auto other = context;
            other.chat = "chat2";
            const auto &table = sheets[0].table;
            const auto sql = "UPDATE `" + table + "` SET id=? WHERE id=?";
            business->ExecuteSQL(context, sql, {std::string("A"), std::string("001")});
            business->ExecuteSQL(context, "INSERT INTO `" + sheets[1].table + "` (id) VALUES (?)", {std::int64_t(7)});
            business->ExecuteSQL(other, sql, {std::string("B"), std::string("001")});
            ASSERT_EQ(2U, business->GetConnTempTables(context).size());

            DBServiceImpl service(*business);
            brpc::Server server;
            ASSERT_EQ(0, server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE));
            ASSERT_EQ(0, server.Start("127.0.0.1:0", nullptr));
            brpc::Channel channel;
            ASSERT_EQ(0, channel.Init(server.listen_address(), nullptr));
            chat2Data::DatabaseService_Stub stub(&channel);
            chat2Data::ReleaseExcelSessionRequest request;
            request.set_request_id(context.request);
            request.set_user_id(context.user);
            request.set_file_id(context.file);
            request.set_chat_session_id(context.chat);
            // 模拟释放成功后重试，第二次调用也应正常完成。
            for (int i = 0; i < 2; ++i)
            {
                brpc::Controller controller;
                chat2Data::ReleaseExcelSessionResponse response;
                stub.ReleaseExcelSession(&controller, &request, &response, nullptr);
                ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
                EXPECT_EQ(request.request_id(), response.request_id());
                EXPECT_EQ(0, response.error_code()) << response.error_msg();
            }
            server.Stop(0);
            server.Join();
            EXPECT_TRUE(business->GetConnTempTables(context).empty());
            EXPECT_EQ(std::vector<std::string>{table}, business->GetConnTempTables(other));
            EXPECT_EQ("001", std::get<std::string>(business->GetTableData(context, table, false, 2, 1).result.rows[0][0]));
            EXPECT_EQ("B", std::get<std::string>(business->GetTableData(other, table, false, 2, 1).result.rows[0][0]));
            EXPECT_EQ(0U, business->GetTableData(context, sheets[1].table, true, 1, 1).count);
        }

        TEST_F(DBMySQL, DropWaitsForImportAndSealsLateRequests)
        {
            SaveFile("uploading");
            const auto read = files.read;
            std::promise<void> entered, finish;
            auto release = finish.get_future();
            files.read = [&](const std::string &id)
            {
                entered.set_value();
                release.wait();
                return read(id);
            };
            business.reset();
            Start();
            const auto workbook = Workbook();
            auto running = std::async(std::launch::async, [&]
                                      { return business->ImportExcel(context, kSource, workbook); });
            entered.get_future().wait();
            EXPECT_EQ(ErrorCode::DB_IMPORT_BUSY, ErrorFrom([&]
                                                           { business->DropExcel(context, kSource); }));
            finish.set_value();
            EXPECT_EQ(2U, running.get().size());

            business.reset();
            files.read = read;
            Start();
            business->DropExcel(context, kSource);
            odb::transaction transaction(metadata->begin());
            file.fdfsFileId.reset();
            file.status = "pending";
            metadata->update(file);
            transaction.commit();
            EXPECT_EQ(ErrorCode::DB_IMPORT_SEALED, ErrorFrom([&]
                                                             { business->ImportExcel(context, kSource, workbook); }));
        }

        TEST_F(DBMySQL, FailedBatchCompensationRetainsCleanupProgress)
        {
            SaveFile("uploading");
            const auto drop = files.drop_excel_table;
            bool failed = false;
            files.drop_excel_table = [&](const std::string &table)
            {
                if (!failed)
                {
                    failed = true;
                    throw Chat2DataException(ErrorCode::DB_CLEANUP_FAILED);
                }
                drop(table);
            };
            business.reset();
            Start();

            // 第二张表的物理列名被 MySQL 拒绝。首张表已建成，必须按清单补偿。
            auto workbook = Workbook();
            workbook.Mutable(1)->mutable_columns(0)->set_name("bad ");
            EXPECT_EQ(ErrorCode::DB_CLEANUP_FAILED, ErrorFrom([&]
                                                              { business->ImportExcel(context, kSource, workbook); }));
            EXPECT_TRUE(failed);
            business->RetryExcelCleanup();
            business->DropExcel(context, kSource);
            auto driver = factory.createDatabase(config);
            ASSERT_TRUE(driver->connect());
            const auto tables = driver->listTables();
            ASSERT_TRUE(tables);
            EXPECT_TRUE(std::none_of(tables.value.begin(), tables.value.end(), DBManifest::IsTableName));
        }

        TEST_F(DBMySQL, RecoveryCleansInterruptedBatchAndRejectsLateImport)
        {
            SaveFile("uploading");
            business.reset();
            const auto table = std::string(DBManifest::kTablePrefix) + Utils::GenerateSecureId() + "_1";
            {
                DBManifest manifest(directory / "state");
                manifest.Add({context.file, kSource, context.user, ExcelBatch::State::Creating, {{"first", table, "_c2d_row", 0, false}}});
            }
            Execute(*metadata, "CREATE TABLE `" + table + "` (id BIGINT)");
            Start();
            auto driver = factory.createDatabase(config);
            ASSERT_TRUE(driver->connect());
            const auto tables = driver->listTables();
            ASSERT_TRUE(tables);
            EXPECT_EQ(tables.value.end(), std::find(tables.value.begin(), tables.value.end(), table));
            EXPECT_EQ(ErrorCode::DB_IMPORT_SEALED, ErrorFrom([&]
                                                             { business->ImportExcel(context, kSource, Workbook()); }));
        }
    }
}

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    gflags::ParseCommandLineFlags(&argc, &argv, true);
    return RUN_ALL_TESTS();
}

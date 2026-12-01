#include "databaseFactory.hpp"
#include "databaseFlags.hpp"
#include "driverDetail.hpp"

#include <gflags/gflags.h>
#include <gtest/gtest.h>
#include <mysql.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <string>

namespace
{
    using namespace chat2data;

    ::testing::AssertionResult succeeded(const DriverStatus &status)
    {
        if (status)
            return ::testing::AssertionSuccess();
        return ::testing::AssertionFailure() << status.error->code << " " << status.error->message;
    }

    class SQLiteDriver : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            // 1. 创建独立的数据库文件。2. 沿用命令行的锁等待设置。3. 以读写方式准备测试表。
            std::string pattern = (std::filesystem::temp_directory_path() / "chat2data-db-driver-XXXXXX").string();
            const int file = mkstemp(pattern.data());
            ASSERT_GE(file, 0);
            close(file);

            _config = SQLiteConfigFromFlags();
            _config.path = pattern;
            _config.readonly = false;
            _db = _factory.createDatabase(_config);
            ASSERT_NE(_db, nullptr);
            ASSERT_TRUE(succeeded(_db->connect()));
        }

        void TearDown() override
        {
            // 1. 释放 SQLite 连接。2. 删除本次测试创建的文件。
            _db.reset();
            if (!_config.path.empty())
                std::filesystem::remove(_config.path);
        }

        DatabaseFactory _factory;
        SQLiteConfig _config;
        std::unique_ptr<IDatabase> _db;
    };

    class MySQLDriver : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            // 1. 读取命令行参数。2. 创建 MySQL 驱动。3. 连接指定的独立测试库。
            _config = MySQLConfigFromFlags();
            ASSERT_TRUE(_config.validConfig()) << "请通过 --db_mysql_* 指定独立测试库和连接参数";
            _db = _factory.createDatabase(_config);
            ASSERT_NE(_db, nullptr);
            ASSERT_TRUE(succeeded(_db->connect()));
        }

        void TearDown() override
        {
            if (!_ownsTable)
                return;

            // 测试管理连接只用来清理本用例创建的表。驱动的执行入口会拒绝 DROP TABLE。
            // mysql_init 创建连接句柄，mysql_close 在离开作用域时释放它。
            const std::unique_ptr<MYSQL, decltype(&mysql_close)> cleanup(mysql_init(nullptr), mysql_close);
            ASSERT_NE(cleanup, nullptr);
            const std::array<mysql_ssl_mode, 5> tlsModes{SSL_MODE_DISABLED, SSL_MODE_PREFERRED, SSL_MODE_REQUIRED,
                                                         SSL_MODE_VERIFY_CA, SSL_MODE_VERIFY_IDENTITY};
            const auto tlsMode = tlsModes.at(static_cast<std::size_t>(_config.tlsMode));
            // mysql_options 沿用测试连接的 TCP、建连时限和 TLS 设置。
            const unsigned int protocol = MYSQL_PROTOCOL_TCP;
            ASSERT_EQ(mysql_options(cleanup.get(), MYSQL_OPT_PROTOCOL, &protocol), 0);
            ASSERT_EQ(mysql_options(cleanup.get(), MYSQL_OPT_CONNECT_TIMEOUT, &_config.connectTimeoutSeconds), 0);
            ASSERT_EQ(mysql_options(cleanup.get(), MYSQL_OPT_SSL_MODE, &tlsMode), 0);
            if (!_config.tlsCaFile.empty())
            {
                ASSERT_EQ(mysql_options(cleanup.get(), MYSQL_OPT_SSL_CA, _config.tlsCaFile.c_str()), 0);
            }
            // mysql_real_connect 连接同一个测试库。mysql_query 只执行由测试生成的清理语句。
            ASSERT_NE(mysql_real_connect(cleanup.get(), _config.host.c_str(), _config.username.c_str(),
                                         _config.password.c_str(), _config.database.c_str(), _config.port, nullptr, 0),
                      nullptr);
            const auto sql = "DROP TABLE " + _db->quoteIdentifier(_table);
            EXPECT_EQ(mysql_query(cleanup.get(), sql.c_str()), 0);
        }

        DatabaseFactory _factory;
        MySQLConfig _config;
        std::unique_ptr<IDatabase> _db;
        std::string _table;
        bool _ownsTable = false;
    };

    TEST(DatabaseFactory, CreatesDriversFromCommandLineSettings)
    {
        // 1. 确认两种驱动均已登记。2. 传入连接设置。3. 由调用方决定何时连接。
        DatabaseFactory factory;
        EXPECT_TRUE(factory.supports(DBType::MYSQL));
        EXPECT_TRUE(factory.supports(DBType::SQLITE));
        EXPECT_EQ(factory.supportedTypes().size(), 2u);

        auto mysql = MySQLConfigFromFlags();
        mysql.username = "tester";
        mysql.database = "orders";
        auto sqlite = SQLiteConfigFromFlags();
        sqlite.path = "orders.db";
        EXPECT_NE(factory.createDatabase(mysql), nullptr);
        EXPECT_NE(factory.createDatabase(sqlite), nullptr);
    }

    void checkOrderOperations(IDatabase &db, const std::string &table)
    {
        // 例如 INSERT INTO orders(id, buyer, note, total, paid) VALUES (?, ?, ?, ?, ?)。
        // 三笔订单混用整数、文本、空值、小数和布尔值，模拟表格导入后按主键分页。
        const auto insert = "INSERT INTO " + table + " (id, buyer, note, total, paid) VALUES (?, ?, ?, ?, ?)";
        const std::string note = "请联系收货人。" + std::string(300, 'x');
        auto first = db.executeModify(insert, {std::int64_t{101}, std::string("张三"), std::monostate{}, 28.5, false});
        ASSERT_TRUE(succeeded(first));
        EXPECT_EQ(first.affectedRows, 1u);
        ASSERT_TRUE(succeeded(db.executeModify(insert, {std::int64_t{102}, std::string("李四"), note, 36.0, false})));
        ASSERT_TRUE(succeeded(db.executeModify(insert, {std::int64_t{103}, std::string("王五"), std::string{}, 49.5, true})));

        const auto select = "SELECT id, buyer, note, total, paid FROM " + table;
        auto page = db.executeQuery(select + " ORDER BY id LIMIT ? OFFSET ?", {std::int64_t{2}, std::int64_t{0}});
        ASSERT_TRUE(succeeded(page));
        ASSERT_EQ(page.rowCount(), 2u);
        EXPECT_EQ(page.columnNames, (std::vector<std::string>{"id", "buyer", "note", "total", "paid"}));
        EXPECT_EQ(page.rowAt(0), (ResultRow{std::int64_t{101}, std::string("张三"), std::monostate{},
                                            28.5, std::int64_t{0}}));
        EXPECT_EQ(page.rowAt(1)[2], CellValue(note));

        // 例如 UPDATE orders SET paid = ? WHERE id = ?。第一笔操作回滚，确认保存后再提交。
        const auto setPaid = "UPDATE " + table + " SET paid = ? WHERE id = ?";
        ASSERT_TRUE(succeeded(db.beginTransaction()));
        ASSERT_TRUE(succeeded(db.executeModify(setPaid, {true, std::int64_t{101}})));
        ASSERT_TRUE(succeeded(db.rollback()));
        auto order = db.executeQuery(select + " WHERE id = ?", {std::int64_t{101}});
        ASSERT_TRUE(succeeded(order));
        EXPECT_EQ(order.rowAt(0)[4], CellValue(std::int64_t{0}));

        ASSERT_TRUE(succeeded(db.beginTransaction()));
        ASSERT_TRUE(succeeded(db.executeModify(setPaid, {true, std::int64_t{101}})));
        ASSERT_TRUE(succeeded(db.commit()));
        order = db.executeQuery(select + " WHERE id = 101");
        ASSERT_TRUE(succeeded(order));
        EXPECT_EQ(order.rowAt(0)[4], CellValue(std::int64_t{1}));

        // 例如 DELETE FROM orders WHERE id = ?。删除订单后，查询仍返回表头。
        order = db.executeQuery(select + " WHERE id = 103");
        ASSERT_TRUE(succeeded(order));
        EXPECT_EQ(order.rowAt(0)[2], CellValue(std::string{}));
        auto removed = db.executeModify("DELETE FROM " + table + " WHERE id = ?", {std::int64_t{103}});
        ASSERT_TRUE(succeeded(removed));
        EXPECT_EQ(removed.affectedRows, 1u);
        order = db.executeQuery(select + " WHERE id = 103");
        ASSERT_TRUE(succeeded(order));
        EXPECT_EQ(order.columnCount(), 5u);
        EXPECT_EQ(order.rowCount(), 0u);
    }

    void checkSqlGuard(IDatabase &db)
    {
        // 只在临时表上验证，连接关闭后自动清理。
        ASSERT_TRUE(succeeded(db.executeModify(
            "CREATE TEMPORARY TABLE guard_orders (id INT PRIMARY KEY, note VARCHAR(80))")));
        ASSERT_TRUE(succeeded(db.executeModify("INSERT INTO guard_orders VALUES (?, ?)", {std::int64_t{1}, std::string("提醒：DROP TABLE；保留订单")})));

        const auto checkRejected = [](const QueryResult &result)
        {
            ASSERT_TRUE(result.error.has_value());
            EXPECT_EQ(result.error->code, driverDetail::SQLRejected);
        };
        checkRejected(db.executeModify("/* 清理命令 */ dRoP TABLE guard_orders"));
        checkRejected(db.executeModify("TRUNCATE TABLE guard_orders"));
        checkRejected(db.executeModify("DELETE FROM guard_orders"));
        checkRejected(db.executeModify("UPDATE guard_orders SET note = ?", {std::string("全部修改")}));
        checkRejected(db.executeQuery("UPDATE guard_orders SET note = '修改' WHERE id = 1"));
        checkRejected(db.executeQuery("SELECT id FROM guard_orders; SELECT 1"));

        const auto result = db.executeQuery("SELECT note, 'DROP TABLE; 示例文字' FROM guard_orders WHERE id = ?", {std::int64_t{1}});
        ASSERT_TRUE(succeeded(result));
        ASSERT_EQ(result.rowCount(), 1u);
        EXPECT_EQ(result.rowAt(0)[0], CellValue(std::string("提醒：DROP TABLE；保留订单")));
    }

    TEST_F(SQLiteDriver, KeepsOrdersWhenSqlIsRejected)
    {
        checkSqlGuard(*_db);
    }

    TEST_F(MySQLDriver, KeepsOrdersWhenSqlIsRejected)
    {
        checkSqlGuard(*_db);
    }

    TEST_F(SQLiteDriver, WritesOrdersThenReopensForReadOnlyPreview)
    {
        const auto table = _db->quoteIdentifier("订单");
        ASSERT_TRUE(succeeded(_db->executeModify("CREATE TABLE " + table + " (id INTEGER PRIMARY KEY, buyer VARCHAR(40) NOT NULL, note TEXT, total REAL, paid INTEGER)")));
        checkOrderOperations(*_db, table);

        // 例如 PRAGMA main.table_xinfo('订单')。预览先取得列定义，再读取已保存的行。
        auto tables = _db->listTables();
        ASSERT_TRUE(succeeded(tables));
        EXPECT_EQ(tables.value, (std::vector<std::string>{"订单"}));
        auto info = _db->getTableStruct("订单");
        ASSERT_TRUE(succeeded(info));
        EXPECT_EQ(info.value.primaryKey, (std::vector<std::string>{"id"}));
        ASSERT_EQ(info.value.columns.size(), 5u);
        EXPECT_EQ(info.value.columns[1].declaredLength, 40u);
        EXPECT_FALSE(info.value.columns[1].nullable);

        ASSERT_TRUE(succeeded(_db->disconnect()));
        _config.readonly = true;
        _db = _factory.createDatabase(_config);
        ASSERT_NE(_db, nullptr);
        ASSERT_TRUE(succeeded(_db->connect()));
        ASSERT_TRUE(succeeded(_db->ping()));
        auto preview = _db->executeQuery("SELECT buyer FROM " + table + " ORDER BY id");
        ASSERT_TRUE(succeeded(preview));
        EXPECT_EQ(preview.rows, (std::vector<ResultRow>{{std::string("张三")}, {std::string("李四")}}));
        EXPECT_FALSE(_db->executeModify("UPDATE " + table + " SET paid = 0 WHERE id = 101"));
    }

    TEST(SQLiteCommandLine, OpensSpecifiedDatabaseForPreview)
    {
        const auto config = SQLiteConfigFromFlags();
        if (config.path.empty())
            GTEST_SKIP() << "传入 --db_sqlite_path 后运行指定文件的预览测试";

        // 例如 SELECT name FROM sqlite_schema，读取指定文件的表清单，只对该文件执行读操作。
        DatabaseFactory factory;
        auto db = factory.createDatabase(config);
        ASSERT_NE(db, nullptr);
        ASSERT_TRUE(succeeded(db->connect()));
        EXPECT_TRUE(succeeded(db->listTables()));
        EXPECT_TRUE(succeeded(db->disconnect()));
    }

    TEST_F(SQLiteDriver, ShowsTheColumnsOfAnEmptyImportedTable)
    {
        // 例如一张只有表头的工作表，建表后仍可为预览返回列名和复合主键。
        ASSERT_TRUE(succeeded(_db->executeModify("CREATE TABLE attendance (employee_id INTEGER, day TEXT, note TEXT, "
                                                 "PRIMARY KEY (day, employee_id)) WITHOUT ROWID")));
        auto info = _db->getTableStruct("attendance");
        ASSERT_TRUE(succeeded(info));
        EXPECT_EQ(info.value.primaryKey, (std::vector<std::string>{"day", "employee_id"}));
        auto preview = _db->executeQuery("SELECT employee_id, day, note FROM attendance ORDER BY day, employee_id");
        ASSERT_TRUE(succeeded(preview));
        EXPECT_EQ(preview.columnNames, (std::vector<std::string>{"employee_id", "day", "note"}));
        EXPECT_EQ(preview.rowCount(), 0u);
    }

    TEST_F(MySQLDriver, ImportsOrdersAndReportsTableStructure)
    {
        auto connection = _db->executeQuery("SELECT CAST(CONNECTION_ID() AS CHAR)");
        ASSERT_TRUE(succeeded(connection));
        _table = "driver_orders_" + std::get<std::string>(connection.rowAt(0)[0]);
        const auto table = _db->quoteIdentifier(_table);
        ASSERT_TRUE(succeeded(_db->executeModify("CREATE TABLE " + table + " (id BIGINT PRIMARY KEY, buyer VARCHAR(40) NOT NULL, note TEXT, total DOUBLE, paid BOOLEAN, "
                                                                           "KEY by_buyer (buyer)) ENGINE=InnoDB COMMENT='订单预览'")));
        _ownsTable = true;
        checkOrderOperations(*_db, table);

        // 例如 SHOW INDEX FROM driver_orders_42。校对表清单、主键和用于查询的索引。
        auto tables = _db->listTables();
        ASSERT_TRUE(succeeded(tables));
        EXPECT_NE(std::find(tables.value.begin(), tables.value.end(), _table), tables.value.end());
        auto info = _db->getTableStruct(_table);
        ASSERT_TRUE(succeeded(info));
        EXPECT_EQ(info.value.primaryKey, (std::vector<std::string>{"id"}));
        EXPECT_EQ(info.value.comment, "订单预览");
        ASSERT_EQ(info.value.columns.size(), 5u);
        EXPECT_EQ(info.value.columns[1].declaredLength, 40u);
        EXPECT_TRUE(std::any_of(info.value.indexes.begin(), info.value.indexes.end(),
                                [](const auto &index)
                                { return index.name == "by_buyer"; }));
    }

    TEST_F(MySQLDriver, KeepsTemporaryTotalsOnTheirConnection)
    {
        ASSERT_TRUE(succeeded(_db->executeModify("CREATE TEMPORARY TABLE driver_totals "
                                                 "(id INT PRIMARY KEY, amount DECIMAL(12, 2), receipt BLOB)")));
        // 例如 SELECT amount, receipt FROM driver_totals WHERE id = ?，金额保留两位小数。
        ASSERT_TRUE(succeeded(_db->executeModify("INSERT INTO driver_totals VALUES (1, 1299.90, X'2544')")));
        auto subtotal = _db->executeQuery("SELECT amount, receipt FROM driver_totals WHERE id = ?", {std::int64_t{1}});
        ASSERT_TRUE(succeeded(subtotal));
        EXPECT_EQ(subtotal.rowAt(0), (ResultRow{std::string("1299.90"), Blob{0x25, 0x44}}));

        // 例如两个用户各自查看汇总表。另一个连接只能访问自己的临时表。
        auto second = _factory.createDatabase(_config);
        ASSERT_NE(second, nullptr);
        ASSERT_TRUE(succeeded(second->connect()));
        EXPECT_FALSE(second->executeQuery("SELECT amount FROM driver_totals"));
        EXPECT_TRUE(succeeded(second->disconnect()));

        if (_config.tlsMode == MySQLTlsMode::Required)
        {
            auto tls = _db->executeQuery("SHOW SESSION STATUS LIKE 'Ssl_cipher'");
            ASSERT_TRUE(succeeded(tls));
            EXPECT_FALSE(std::get<std::string>(tls.rowAt(0)[1]).empty());
        }

        // 1. 关闭连接。2. 用同一套参数重新连接。3. 检查旧连接上的临时表已释放。
        ASSERT_TRUE(succeeded(_db->disconnect()));
        ASSERT_TRUE(succeeded(_db->connect()));
        EXPECT_FALSE(_db->executeQuery("SELECT amount FROM driver_totals"));
        EXPECT_TRUE(succeeded(_db->ping()));
    }
}

int main(int argc, char **argv)
{
    // 1. Google Test 先读取测试选项。2. gflags 再读取数据库参数。3. 执行测试。
    ::testing::InitGoogleTest(&argc, argv);
    gflags::ParseCommandLineFlags(&argc, &argv, true);
    if (argc != 1)
    {
        ADD_FAILURE() << "数据库连接参数请使用 --db_mysql_* 或 --db_sqlite_*";
        return 1;
    }
    return RUN_ALL_TESTS();
}

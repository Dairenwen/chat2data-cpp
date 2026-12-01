# 数据库驱动层

**系统身份** 你是一名熟悉 C++17、MySQL C API 和 SQLite3 C API 的后端开发工程师。

**任务** 为数据库子服务实现统一的 MySQL 和 SQLite 驱动。先阅读 [项目规则](../mustRead/AGENTS.md)、[项目介绍](../mustRead/Project.md)和 [驱动设计](../../docs/数据库子服务.md#31-数据库驱动封装)，再阅读 [数据库子服务提示词](dbService.md)了解调用方式。

- 驱动代码放在 `svc_dbService/dbDriver/`，使用 `chat2data` 命名空间和项目惯用的 `.hpp`、`.cpp`文件风格。
- 本阶段交付可单独编译和测试的驱动库。
- 数据库子服务通过`IDatabase`调用该库，负责用户权限、连接归属、备份表和文件流程。
- 两个驱动在执行前调用 `SQLValidator::Check`，接口声明在 `common/utils.hpp`，实现在 `common/utils.cpp`。数据库子服务负责核对用户能访问哪些表和列。

## 1. 驱动接口与工厂

使用抽象接口 `IDatabase`。MySQL 和 SQLite 驱动各自继承并实现该接口。工厂根据配置创建对应实例。配置与驱动都用统一接口交给业务层。

```mermaid
classDiagram
    class DBConfig {
        <<Abstract>>
        +getType() DBType
        +validConfig() bool
    }
    class IDatabase {
        <<Interface>>
    }
    class DatabaseFactory {
        +registerDriver(type, creator)
        +createDatabase(config) unique_ptr~IDatabase~
    }
    DBConfig <|-- MySQLConfig
    DBConfig <|-- SQLiteConfig
    IDatabase <|.. MySQLDatabase
    IDatabase <|.. SQLiteDatabase
    DatabaseFactory ..> DBConfig : 检查配置
    DatabaseFactory ..> MySQLDatabase : 创建
    DatabaseFactory ..> SQLiteDatabase : 创建
```

| 接口                                           | 行为                                           |
| ---------------------------------------------- | ---------------------------------------------- |
| `connect`、`disconnect`、`ping`          | 打开、关闭和检查实际连接                       |
| `listTables`、`getTableStruct`             | 读取当前库的表清单，以及表的列、主键等元数据   |
| `executeQuery(sql, params)`                  | 执行查询并返回列信息和数据行                   |
| `executeModify(sql, params)`                 | 执行写入或内部结构操作，并返回执行结果         |
| `beginTransaction`、`commit`、`rollback` | 在同一条实际连接上控制事务                     |
| `quoteIdentifier`                            | 按数据库方言引用一个已经核对的表名、库名或列名 |
| `convertExcelTypeToSql`                      | 把业务层已确认的列类型转换为本数据库的列声明   |

- `DBType` 支持 `MYSQL` 和 `SQLITE`。`MySQLConfig`、`SQLiteConfig` 各自实现 `validConfig()`。
- MySQL 配置包括服务器地址、端口、库名、账号、密码、字符集、超时和 TLS 设置。
- SQLite 配置包括已存在的本地数据库路径和只读设置。
- 命令行入口先解析 gflags，再使用 `MySQLConfigFromFlags()` 或 `SQLiteConfigFromFlags()` 取得连接设置。工厂接收这份设置，便于每个驱动各自保存连接参数。
- 启动时登记两种驱动的创建方式。`DatabaseFactory` 支持登记创建方法、查询已支持类型和按配置创建。
- 保护登记表的并发访问，创建函数在登记表锁之外执行。
- 配置和驱动类型匹配后，以 `std::unique_ptr<IDatabase>` 移交驱动，调用方随后执行 `connect()`。
- 每个驱动实例持有一条实际连接。事务、临时表及其后续操作使用这条连接。数据库子服务安排同一连接上的执行顺序，并决定何时关闭连接。

## 2. 参数和结果

### 2.1 SQL 参数

SQL 参数固定使用 C++17 的 `std::variant`。按占位符的顺序把参数装进列表。两个驱动共用同一套类型。

```cpp
using PreparedParam = std::variant<std::monostate, std::int64_t, double, std::string, bool>;
using PreparedParams = std::vector<PreparedParam>;
```

| C++ 类型           | 表示的数据                           |
| ------------------ | ------------------------------------ |
| `std::monostate` | SQL `NULL`                         |
| `std::int64_t`   | 有符号 64 位整数                     |
| `double`         | 双精度浮点数                         |
| `std::string`    | 文本，空字符串保留为有效值           |
| `bool`           | 布尔值，按驱动转换为数据库可接受的值 |

- 编译好 SQL 后核对占位符数量。用 `std::visit` 或 `std::get_if` 按 `std::variant` 当前持有的类型绑定。类型状态由 `std::variant` 表达。转换超出范围时返回参数错误。
- 查询和修改各保留一个统一入口。固定语句可以传入空参数列表，需要传数据值时使用占位符。参数值和字节长度保留到数据库完成读取。
- 表名、列名与库名通过 `quoteIdentifier` 处理。**MySQL 使用反引号，SQLite 使用双引号。**由调用方传入各部分，驱动按方言逐个引用。

### 2.2 元数据和执行结果

- `TableInfo` 返回表名和按原顺序排列的列。按数据库实际能力提供主键列顺序、索引和表注释。列信息记录名称、类型、是否允许 `NULL`、默认值、自增和声明长度。数据库缺少对应信息时用可选字段表达。
- `QueryResult` 保留列名、列类型、数据行、影响行数、成功状态和底层错误。支持读取行数、列数和指定行。对空表也返回列信息。查询行数与写入影响行数分别记录，计数使用足够宽的整数。
- 读取结果时区分 SQL `NULL`、空字符串和空 BLOB。保留整数范围和精确小数信息。驱动返回值及其类型，由数据库子服务把结果转换为 `Protobuf`，网关按约定生成 HTTP JSON。

### 2.3 执行前检查 SQL

- 查询入口接受 `SELECT`。MySQL 还接受 `SHOW`、`DESC` 和 `DESCRIBE`。写入入口接受 `INSERT`、`REPLACE`、带外层 `WHERE` 的 `UPDATE` 和 `DELETE`，以及建表和建索引语句。事务通过驱动的事务接口控制。
- 检查按两种数据库的规则区分 SQL、文本、名称和普通注释，一次处理一条语句。公共执行入口拒绝删库删表、清空表、文件读写、受限函数和超出支持范围的命令。MySQL 可执行注释和优化器提示也会被拒绝。
- 检查失败时返回驱动错误 `-5`。绑定参数仍按数据值处理。外层 `WHERE` 只说明语句带条件，实际影响范围、表归属和用户权限由业务层核对。

## 3. MySQL 驱动实现

在 `mysqlDatabase.hpp` 和 `mysqlDatabase.cpp` 实现 `MySQLDatabase`。按需要使用局部辅助对象管理参数或结果缓冲区。详见 [MySQL 接口清单](../../docs/数据库子服务.md#312-mysql-与-sqlite-的操作)。

| 步骤               | C API 与处理要求                                                                                                                                                                                                                                                                |
| ------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 建立和检查连接     | 用 `mysql_init`、`mysql_options`、`mysql_real_connect` 完成配置和建连。建连前设置字符集、超时和 TLS。使用 `mysql_ping` 检查连接，保持自动重连关闭                                                                                                                       |
| 执行固定语句       | 用 `mysql_real_query` 按实际字节数发送单条语句。用 `mysql_field_count` 判断结果列。用 `mysql_use_result` 逐行读取，或用 `mysql_store_result` 缓冲已控大小的结果。通过 `mysql_fetch_fields`、`mysql_fetch_row`、`mysql_fetch_lengths` 取得列信息、数据行和值的长度 |
| 绑定并执行参数     | 用 `mysql_stmt_init`、`mysql_stmt_prepare` 和 `mysql_stmt_param_count` 准备语句并核对数量，再用 `mysql_stmt_bind_param` 和 `mysql_stmt_execute` 执行                                                                                                                  |
| 读取预编译结果     | 用 `mysql_stmt_result_metadata`、`mysql_stmt_bind_result`、`mysql_stmt_fetch` 逐行读取。遇到 `MYSQL_DATA_TRUNCATED` 时用 `mysql_stmt_fetch_column` 取完整列值。遇到 `MYSQL_NO_DATA` 时结束读取                                                                      |
| 记录修改和错误     | 用 `mysql_affected_rows` 或 `mysql_stmt_affected_rows` 读取本次写入的影响行数。分别从连接和语句读取对应的错误码及说明                                                                                                                                                       |
| 获取元数据         | 限定在当前数据库查询 `INFORMATION_SCHEMA`，读取表、列、索引和主键信息。业务层负责筛选授权表及原表                                                                                                                                                                             |
| 控制事务和释放资源 | 用 `START TRANSACTION`、`mysql_commit`、`mysql_rollback` 控制事务。依次释放结果、语句和连接                                                                                                                                                                               |

- 为 `MYSQL_BIND` 提供拥有稳定地址的缓冲区。输入和结果分别保存数据地址、长度以及所需的空值或错误标记。布尔及状态标记使用可直接取地址的存储，绑定持续期间保持地址有效。
- 通过 C API 给出的长度读取文本和二进制值。保留有符号及无符号整数的范围，`DECIMAL` 值按精确文本返回。采用整批缓冲时先控制结果大小。
- 用 RAII 封装 `MYSQL`、`MYSQL_STMT` 和 `MYSQL_RES` 资源，配对调用 `mysql_close`、`mysql_stmt_close`、`mysql_free_result`。语句结果按需用 `mysql_stmt_free_result` 释放。连接失效时返回错误，由上层处理该连接的资源。
- 保持多语句执行选项关闭，让每次驱动调用对应一条语句。语句可访问的表与可执行的操作由数据库子服务决定。

## 4. SQLite 驱动实现

在 `sqliteDatabase.hpp` 和 `sqliteDatabase.cpp` 实现 `SQLiteDatabase`。接收业务层准备好的本地文件路径。详见 [SQLite 接口清单](../../docs/数据库子服务.md#312-mysql-与-sqlite-的操作)。

| 步骤               | C API 与处理要求                                                                                                                                                             |
| ------------------ | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 打开和检查连接     | 用 `sqlite3_open_v2` 按 `SQLITE_OPEN_READONLY` 或 `SQLITE_OPEN_READWRITE` 打开已存在的文件。用 `sqlite3_db_readonly` 检查实际模式。连接检查可执行固定的 `SELECT 1` |
| 准备语句           | 用 `sqlite3_prepare_v2` 准备一条语句，检查末尾内容仅为可忽略的空白或普通注释。用 `sqlite3_bind_parameter_count` 核对顺序占位符的数量                                     |
| 绑定参数           | 对应调用 `sqlite3_bind_null`、`sqlite3_bind_int64`、`sqlite3_bind_double`、`sqlite3_bind_text`，布尔值用 `sqlite3_bind_int` 传入 `0` 或 `1`                    |
| 执行与取结果       | 读取列数、列名和可取得的声明类型。`sqlite3_step` 返回 `SQLITE_ROW` 时读取一行，返回 `SQLITE_DONE` 时确认完成。按 `sqlite3_column_type` 读取每个值的实际类型          |
| 记录修改和错误     | 写入完成后读取本次的 `sqlite3_changes64`。建表等结构操作单独报告结果。用 `sqlite3_errmsg` 记录底层错误                                                                   |
| 获取元数据         | 用 `sqlite_schema` 获取表清单，按需要用 `PRAGMA table_info` 或 `PRAGMA table_xinfo` 读取列信息。复合主键按主键列位置返回                                               |
| 控制事务和释放资源 | 用 `sqlite3_exec` 执行驱动内的固定事务命令。用 `sqlite3_finalize` 释放语句，用 `sqlite3_close` 关闭连接                                                                |

- 用 `sqlite3_busy_timeout` 控制等待文件锁的时间。等待时间计入本次调用。操作出错时返回明确状态。
- 文本和 BLOB 通过对应的列读取函数获取，并使用 `sqlite3_column_bytes` 取得字节长度。结果在语句缓冲区失效前复制到驱动的结果结构。
- 用 RAII 管理 `sqlite3` 和 `sqlite3_stmt`。若 `sqlite3_exec` 分配错误文本，读取后用 `sqlite3_free` 释放。连接关闭后，由业务层清理对应的本地副本。

## 5. 构建和验证

- 驱动库声明 C++17 并关闭编译器扩展，显式链接 MySQL C 客户端和 SQLite3。公共头文件提供配置、工厂、元数据和统一接口。具体驱动文件管理原生 C API 及其资源。
- 在 `tests/svc_dbService` 中测试，使用项目已有的 Google Test 和 CTest。MySQL 测试使用测试库，SQLite 测试使用临时文件。覆盖工厂、连接和 SQLite 只读模式，并验证 SQL 被拒绝后临时表里的数据保持原样。
- 覆盖直接查询、带参数查询、写入、事务提交和回滚、同连接临时表、复合主键、空结果、带中文的标识符，以及执行失败后的资源释放。
- 验证 `std::variant` 的五种参数和数量检查，再验证长文本、SQL `NULL`、空文本、空 BLOB、大整数和精确小数的读取结果。
- 用实际数据库验证参数绑定、查询结果和连接行为。MySQL 测试使用指定测试库，SQLite 测试自行创建和清理临时文件。

## 依赖库及参考代码

1. MySQL 使用开发环境的 MySQL 8 系列 `libmysqlclient`。连接设置和参数绑定分别参考 [MySQL 连接选项](https://dev.mysql.com/doc/c-api/8.4/en/mysql-options.html)和 [预编译语句的数据结构](https://dev.mysql.com/doc/c-api/8.4/en/c-api-prepared-statement-data-structures.html)。
2. SQLite 使用 SQLite3 3.37 或更新版本。语句准备和影响行数分别参考 [SQLite 语句准备](https://www.sqlite.org/c3ref/prepare.html)和 [SQLite 影响行数](https://www.sqlite.org/c3ref/changes.html)。
3. gflags 负责读取连接参数。参考 [连接参数入口](../../svc_dbService/dbDriver/databaseFlags.hpp)、[统一驱动接口](../../svc_dbService/dbDriver/database.hpp)和 [驱动工厂](../../svc_dbService/dbDriver/databaseFactory.cpp)。
4. 用 Google Test 和 CTest 验证，参考 [驱动构建](../../svc_dbService/CMakeLists.txt)及 [驱动测试](../../tests/svc_dbService/databaseDriver_test.cpp)。SQL 检查参考 [公共工具](../../common/utils.hpp)、[MySQL 注释规则](https://dev.mysql.com/doc/refman/8.4/en/comments.html)和 [SQLite 连接设置](https://www.sqlite.org/c3ref/c_dbconfig_defensive.html)。

表清单和表结构接口读取当前数据库里的常规表。临时表在创建它的连接上通过 SQL 读取。例如 `SELECT * FROM worksheet_copy LIMIT 0` 返回列名和列类型，可用来预览列结构。

从 `chat2data` 项目根目录配置 CMake。构建目标为 `db_driver`，测试目标为 `db_driver_test`，测试程序位于 `build/svc_dbService/`。连接参数直接用 gflags 在命令行中指定。

| 用途               | gflags 参数                                                                                                                               |
| ------------------ | ----------------------------------------------------------------------------------------------------------------------------------------- |
| MySQL 地址和登录   | `--db_mysql_host`、`--db_mysql_port`、`--db_mysql_database`、`--db_mysql_user`、`--db_mysql_password`                           |
| MySQL 字符集和超时 | `--db_mysql_charset`、`--db_mysql_connect_timeout_seconds`、`--db_mysql_read_timeout_seconds`、`--db_mysql_write_timeout_seconds` |
| MySQL TLS          | `--db_mysql_tls_mode`、`--db_mysql_tls_ca_file`                                                                                       |
| SQLite             | `--db_sqlite_path`、`--db_sqlite_readonly`、`--db_sqlite_busy_timeout_ms`                                                           |

工厂和 SQLite 临时文件测试随 `BUILD_TESTING` 注册，可用 CTest 运行。通过 `--db_sqlite_path` 指定现有文件时，指定文件预览用例只执行读操作。MySQL 测试使用独立测试库，通过测试程序直接传入参数。下面的密码和文件路径是示例值。

```bash
./build/svc_dbService/db_driver_test --gtest_filter='MySQLDriver.*' \
  --db_mysql_host=mysql-service --db_mysql_port=3306 \
  --db_mysql_database=driver_test --db_mysql_user=driver_tester \
  --db_mysql_password='<测试账号密码>' --db_mysql_tls_mode=required

./build/svc_dbService/db_driver_test --gtest_filter='SQLiteCommandLine.*' \
  --db_sqlite_path=/tmp/preview.db --db_sqlite_readonly=true --db_sqlite_busy_timeout_ms=1000
```

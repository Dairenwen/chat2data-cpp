**系统身份** 你是一个资深的 C++ 后端开发工程师，熟悉网关服务、brpc 通信和数据库子服务的对接。

**任务** 完成网关子服务中与数据库子服务对接的 5 个 HTTP 接口。路由和处理函数已经存在，在原有占位处理函数中补齐 RPC 调用与 HTTP 响应。

**要求如下**

1. 先阅读项目规则。HTTP 路由、字段和响应格式以接口设计第 1.4 节为准，RPC 消息和方法以数据库 proto 为准，并核对前端使用的字段。 [项目规则](../mustRead/AGENTS.md) · [项目规范](../mustRead/Project.md) · [接口设计](../../docs/接口设计.md) · [数据库子服务设计](../../docs/数据库子服务.md) · [数据库 RPC](../../proto/dbService.proto) · [前端调用](../../wwwroot/src/api/db.ts)
2. 使用 `GatewayServiceImpl` 已有的 5 个路由和处理函数。 [头文件](../../svc_gatewayService/gatewayServiceImpl.hpp) · [实现文件](../../svc_gatewayService/gatewayServiceImpl.cpp)

   | HTTP 路由                          | 网关处理函数            | 数据库 RPC             |
   | ---------------------------------- | ----------------------- | ---------------------- |
   | `POST /api/db/connect`           | `ConnectDatabase`     | `ConnectDatabase`    |
   | `GET /api/db/tables`             | `ListDatabaseTables`  | `ListTables`         |
   | `POST /api/db/disconnect`        | `DisconnectDatabase`  | `DisconnectDatabase` |
   | `POST /api/db/table/data`        | `GetTableData`        | `GetTableData`       |
   | `POST /api/db/connection/status` | `GetConnectionStatus` | `GetConnTempTables`  |
3. 参考现有文件接口，按以下流程实现。

   - 从查询参数或 JSON 请求体解析 `requestId`、`sessionId` 和业务参数，校验接口需要的字段。
   - 复用 `AuthorizeUser` 校验登录会话，登录会话无效时结束处理。将鉴权得到的 `user_id` 与 `request_id`、`session_id` 一起写入 RPC 请求。
   - 通过 `SvcChannels` 和现有 `FLAGS_db_service` 找到数据库服务信道，使用 `chat2Data::DatabaseService_Stub` 和 `brpc::Controller` 调用 RPC。检查 RPC 是否调用成功、响应的请求 ID 是否一致，以及服务返回的业务错误码。建连和断连沿用文件写操作的转发方式，由调用方决定是否重试。
   - JSON 解析使用 `Utils::ParseJsonObject` 和已有字段读取工具，序列化使用 `BreezeUtil::JSON`。优先复用 `Reply`、`ReplyError` 和公共错误码。对参数错误、鉴权失败、服务不可用和 RPC 调用失败，沿用现有网关状态码约定；数据库服务的业务错误保留原错误码和错误信息。
4. 按各接口原有的 HTTP 契约组装请求和响应。

   - **建立数据库连接** 根据 `database.type` 选取 `MySQL` 或 `SQLite` 配置，填入 proto 对应分支。MySQL 使用 `host`、`port`、`name`、`username`、`password`、`charset`，空密码交由数据库校验。SQLite 使用上传接口返回的 `fileId` 和布尔值 `readonly`。成功后返回 `result.connectionId`。
   - **获取数据库中表列表** 从 URL 查询参数取 `connectionId`，将 RPC 表名集合映射为 `result.tableList`，无表时返回空数组。
   - **断开数据库连接** 从 JSON 取 `connectionId`，成功响应使用 `requestId`、`errorCode` 和 `errorMsg`。
   - **获取表数据** 从 JSON 取 `connectionId`、`tableName` 和布尔值 `forceOriginal`，将 `false` 按原值传递，由数据库服务选择数据来源。按接口文档返回 `result.tableSchema.columnInfo` 和 `result.tableData.rows`，每行以字符串数组 `cells` 表示。
   - **获取指定连接的临时表列表** 从 JSON 取 `connectionId`，将 RPC 结果中的 `temp_tables` 和 `has_modifications` 分别映射为顶层 `tempTables` 和 `hasModifications`。无修改时保留空数组和 `false`。
5. 改动范围限于这 5 个网关 HTTP 接口及其构建和验证。SQLite 文件归属、副本管理和表数据读取由数据库服务处理。`IsSQLiteFileInUse`、`ReleaseExcelSession` 等内部 RPC 继续由服务之间调用。日志和流程注释按现有网关接口书写，连接密码仅用于构建 RPC 请求。
6. 在网关的 `CMakeLists.txt` 中让 `gateway_service` 链接现有的 `db_service_proto`，并编译该目标。更新现有占位测试中这 5 条路由的预期。有联调条件时，分别使用 MySQL 和已上传的 SQLite 文件验证建连、列出表、读取表数据、查询连接状态和断连。 [网关构建配置](../../svc_gatewayService/CMakeLists.txt) · [网关测试](../../tests/svc_gatewayService/gateway_test.cpp)

---

先阅读 `mustRead` 目录下的文件，再按上述流程完成这 5 个数据库网关接口。实现后核对 HTTP 响应字段，并确认网编译通过。

# 数据库子服务

**系统身份** 你是一名熟悉 C++17、brpc、Protobuf 和数据库业务的后端开发工程师。

**任务** 实现数据库子服务的连接管理、业务处理、RPC 接口和服务器启动。先阅读 [项目规则](../mustRead/AGENTS.md)、[项目介绍](../mustRead/Project.md)和 [数据库子服务设计](../../docs/数据库子服务.md)，再对照 [接口设计](../../docs/接口设计.md)和 [数据库驱动层提示词](dbDriver.md)。

当前 `svc_dbService/dbDriver/` 已提供驱动实现，数据库业务层和 RPC 服务处于待接入阶段。`svc_aiService/` 是预留目录。网关已有五条数据库 HTTP 路由，当前返回 `501/701`。文件子服务已经接通 Excel 解析，它的数据库下游方法目前返回依赖错误。以这些现状为起点搭建本服务。对接规则见 [网关实现](../../svc_gatewayService/gatewayServiceImpl.cpp)和 [文件下游接口](../../svc_fileService/fileDependencies.hpp)。

## 1. 职责和数据归属

| 部分                    | 负责的工作                                                                                                                 |
| ----------------------- | -------------------------------------------------------------------------------------------------------------------------- |
| 数据库子服务            | 核对用户与数据的归属，管理连接和本地 SQLite 副本。组织 Excel 入库、预览和清理。决定 SQL 可以访问哪些表，以及何时使用备份表 |
| 数据库驱动层            | 提供 `IDatabase` 和驱动工厂。负责 MySQL 和 SQLite 的实际连接、参数绑定、语句执行、事务和结果读取                         |
| 公共 SQL 工具           | 驱动通过 `common/utils.hpp` 的 `SQLValidator::Check` 检查受限操作。数据库子服务校验用户、表和列的访问范围              |
| 文件子服务              | 通过 ODB 管理文件元数据和工作表映射。调用 Excel 解析服务，并管理 FastDFS 原件                                              |
| 用户子服务              | 通过 ODB 管理固定结构的用户及登录会话数据，提供登录鉴权                                                                    |
| AI 子服务与 ModelBridge | AI 子服务维护业务会话和资源关联。ModelBridge 管理模型会话和消息，接入 `DataManager` 后使用自己的 SQLite 存储             |

服务代码归入 `svc_dbService/`，协议归入 `proto/`，公共 SQL 分析归入 `common/`。网关、文件、用户和 AI 子服务通过现有或规划的调用边界协作。实现阶段若需改动这些调用方、调整公共协议，或确定普通退出登录的连接回收范围，先和需求方确认具体变更。

## 2. RPC 接口

数据库服务严格使用 [接口设计第 2.6 节](../../docs/接口设计.md#26-存储子服务)列出的 13 个 RPC，名称和签名以 [dbService.proto](../../proto/dbService.proto) 为准。协议服务为 `chat2Data.DatabaseService`，使用 `proto3` 和 `cc_generic_services = true`。导入请求直接引用现有 `WorksheetData`。定义结果消息时，先核对协议包中已有的列、行和文件消息名称。见 [数据库 RPC 设计](../../docs/数据库子服务.md#23-内部-rpc)和 [Excel 解析协议](../../proto/excelParseService.proto)。

| RPC                    | 调用方及用途                            | 主要请求和结果                                                                                      |
| ---------------------- | --------------------------------------- | --------------------------------------------------------------------------------------------------- |
| `ConnectDatabase`    | 网关 `POST /api/db/connect`           | 接收 MySQL 配置或 SQLite 的 `file_id` 和 `readonly`，返回连接 ID                                |
| `DisconnectDatabase` | 网关 `POST /api/db/disconnect`        | 按连接 ID 关闭连接并清理它的资源                                                                    |
| `ListTables`         | 网关 `GET /api/db/tables`             | 按连接 ID 返回当前用户可访问的原表名                                                                |
| `GetTableData`       | 网关及文件服务预览数据                  | 按连接 ID、表名、`force_original` 和分页参数返回表结构与当页数据；Excel 场景携带业务文件 ID       |
| `GetConnTempTables`  | 网关 `POST /api/db/connection/status` | 按连接 ID 返回已修改的原表名及是否有修改                                                            |
| `GetTableStruct`     | AI 获取表结构                           | 按连接和表名返回有序列信息及可取得的主键等信息                                                      |
| `GetSampleData`      | AI 获取少量样本                         | 基于同一数据范围，按 `limit` 返回列信息和采样行                                                   |
| `ExecuteSQL`         | AI 执行 SQL                             | 接收连接和 SQL。查询返回列、类型及行，修改返回影响行数及执行状态                                    |
| `ImportExcelData`    | 文件服务导入工作表                      | 接收 `file_id`、`fdfs_file_id` 和按工作簿排序的整组工作表，按原顺序返回原名、实际表名和导入行数 |
| `ReleaseExcelSession` | AI 服务单独删除 Excel 会话 | 释放属于该用户、文件和聊天会话的所有工作表副本，保留原表和其他会话的副本 |
| `DropTableExcel`     | 文件服务清理工作表                      | 按文件和原件批次清理对应的动态表及备份                                                              |
| `IsSQLiteFileInUse` | 文件服务删除 SQLite 原件前查询 | 接收业务 `file_id`，返回当前单个节点的连接占用状态 |
| `DeleteUserAllConn`  | 用户资源回收调用方批量关闭连接          | 按可信的用户 ID 回收该用户的普通连接。默认 Excel 连接随服务生命周期管理                             |

- 请求携带 `request_id`。面向用户资源的操作携带已鉴权的 `user_id` 和相应的 `session_id`。Excel 聊天操作还携带 `file_id` 和 `chat_session_id`。内部清理 `ReleaseExcelSession` 直接使用会话记录的 `user_id`、`file_id`、`chat_session_id`，支持登录过期后的启动恢复。
- 响应回传请求 ID。成功时 `error_code = 0`、`error_msg` 为空。失败时清空本次业务结果，并使用 `300～399` 范围内的数据库服务错误码。调用下游时先检查 brpc 传输状态，再检查响应的请求 ID 和业务错误码。
- 依照 [网关 HTTP 约定](../../docs/数据库子服务.md#22-网关对外接口)和 [前端调用代码](../../wwwroot/src/api/db.ts)校对 RPC 的映射。表结构和数据分别映射到 `result.tableSchema` 和 `result.tableData`。连接状态映射为顶层的 `tempTables` 和 `hasModifications`。
- 写入 RPC 的调用方将信道自动重试次数设为 `0`。结果确认、补偿和重试由对应的业务流程控制。当前由调用边界和测试替身验证待接通的链路，正式请求以实际完成的操作为准。

## 3. 连接和表预览

1. `DBConnMgr` 使用驱动工厂创建连接，成功后生成连接 ID，记录所属用户、登录会话、节点和最近活动时间。每次访问都先核对连接归属。同一连接的操作依次进行，连接列表的锁用于保护记录。
2. MySQL 校验地址、端口、库名和账号，再把配置交给驱动。密码只用于连接，展示信息和日志使用资源标识。
3. SQLite 先登记文件占用，再调用文件服务的 `GetSQLiteFile`。文件服务核对归属、就绪状态和文件类型，返回原件的 FastDFS ID。数据库子服务将原件下载到连接专用目录，按 `readonly` 打开该副本。连接占用由 `DBConnMgr` 管理。文件子服务提交删除中状态后调用内部 `IsSQLiteFileInUse`，根据连接管理器的结果决定是否清理原件。查询失败时保留原件和删除中状态。
4. 主动断开、空闲到期、建连失败和服务退出走同一套清理流程。先标记关闭并等在途操作结束。清理备份并关闭驱动后，再移除 SQLite 副本和关联日志文件。全部清理完成后释放占用。清理失败时记录剩余资源，供后续重试。

- 服务启动时建立内部 `excel_default` MySQL 连接。普通连接可按空闲一小时回收，每五分钟检查一次。首阶段运行一个 `dbService` 实例，连接和 SQLite 副本都留在所属进程。多节点接入以按连接路由、完整的占用检查和用户连接回收为前提。
- `ListTables` 返回授权范围内的原表。`GetTableData` 在 `force_original = true` 时读取原表，取 `false` 时优先读取当前连接的备份。列结构与数据使用同一张表。状态接口返回对应的原表名。
- 数据库预览默认取第 1 页，每页 50 行，页容量范围为 1～100。优先按主键或其他可确定顺序的列分页。空表返回列结构和空行列表。取列、计数或读取数据失败时返回相应错误。

## 4. Excel 工作表的导入、预览和清理

### 4.1 导入

1. 校验文件归属、上传状态和原件批次，检查列定义与每行的单元格数量。**用Excel解析过后的结果确认入库类型**。保留编号的前导零以及需要原样保存的日期或错误文本。只有 `Empty` 类型写成 SQL `NULL`，文本 `NULL` 和空字符串作为原值保存。
2. 按业务文件、原件批次和工作表序号分配实际表名，在持久化清单登记表名和进度后再建表。用独立的内部字段记录行序，字段名与现有用户列区分。插入数据时通过驱动的 `PreparedParams` 按占位符顺序传值，每个参数固定使用 C++17 的 `std::variant`。
3. 全批完成后按工作簿顺序返回映射和数据行数。文件服务核对结果后，在同一事务保存映射、完成时间和就绪状态。业务写入以实际导入行数为准，表头单独由列定义表达。

- 同一文件的导入和清理使用数据库子服务自己的导入锁。读取文件记录的锁保持短时，文件子服务的上传锁由文件子服务管理。
- 失败时回滚当前事务内的数据写入，按清单另行清理已创建的表。MySQL 建表和删表按各自的事务边界处理。异常退出后按清单恢复，读取文件的最终状态后决定保留或清理。
- 导入 RPC 超时后，旧请求可能仍在执行。清理遇到在途导入时返回处理中。确认可清理后，在同一文件锁下先封存该批次，再按记录删表。迟到的同批导入根据批次状态返回结果。

### 4.2 预览和删除

- 文件服务通过已有 `GetTableData` RPC 预览工作表，传入 `excel_default`、可信用户身份、业务文件 ID、映射表名、分页参数和 `force_original = true`。数据库服务核对文件归属、就绪状态和实际表名映射。文件服务内部的预览适配方法将结果转换为 `FilePreviewSheet`。按原列序和导入行序返回用户数据，行总数从表头下方开始统计。页码和页容量传 `0` 时分别采用第 1 页和每页 50 行，页容量范围为 1～100。只有表头时返回空的第一页，越过末页时返回参数错误。
- 文件预览按现有协议将 SQL `NULL` 显示为空字符串。RPC 输出文本保持有效 UTF-8，二进制值在输出边界转换为 Base64，并在支持类型的响应中保留其类型。
- `ReleaseExcelSession` 复用整文件清理的副本释放步骤。逐个关闭匹配的专属连接，成功后移除记录。已释放时返回成功，失败项留给重试。导入批次保持原状态。
- `DropTableExcel` 按业务文件和原件批次定位动态表及其备份。已经清理的表按完成处理。失败时保留进度以便重试。文件元数据、映射和 FastDFS 原件的删除流程由文件子服务完成。

## 5. AI 数据准备与 SQL 执行

1. 智能 DB 使用当前用户的连接。智能 Excel 使用 `excel_default`，按用户、文件和聊天会话确定访问范围。AI 通过 `GetTableStruct` 读取结构，再用 `GetSampleData` 读取同一范围的数据。默认采样按现有设计取 5 行，调用方可在上限内指定数量，例如请求 10 行。
2. `DBBusiness` 在执行前识别语句引用的表和列，核对连接归属、文件映射、聊天上下文及每个读写目标。驱动执行时通过 `SQLValidator::Check` 检查语句边界和受限操作。
3. 首阶段放行能明确核对范围的单条查询、元数据读取和行级修改。`INSERT`、`UPDATE`、`DELETE`、`REPLACE` 在授权范围内的备份上执行。SQLite 只读连接接到写操作时返回错误。多语句、管理操作、文件读写、连接配置变更以及超出支持范围的结构修改或复杂语句返回校验错误。
4. 第一次写入时创建工作副本，后续写入沿用同一副本。普通数据库按连接隔离，Excel 按用户、文件和聊天会话隔离。只改写已识别的表引用，并复查改写后的实际目标。按操作需要保留主键、唯一约束和自增规则，先验证备份具备所需语义，再开放相应写操作。
5. 提交成功后才记录已修改的原表。执行失败时回滚本轮写入，已有副本保留上一次成功的结果，并按状态清理本轮新建的副本。仅在当前连接可见的临时表始终用创建它的连接访问。普通备份表记录归属和清理进度，供重试及重启后清理。

- SQL 中需要外部数据值时，通过占位符和 `PreparedParams` 传给驱动。业务层核对标识符的权限，驱动按 MySQL 或 SQLite 的规则引用标识符。
- 设置查询行数、样本数、执行时间及响应大小上限，超限时返回可识别的业务错误。SQL 分析结果用于决定是否放行，参数绑定和数据库权限负责各自的校验。

## 6. RPC 实现和程序主流程

1. `DBServiceImpl` 校验请求字段并交给 `DBBusiness`，使用 `brpc::ClosureGuard` 完成回调。将驱动错误映射为业务错误，将驱动结果转换为 Protobuf 消息。
2. `main.cpp` 按现有服务方式读取 gflags、初始化 BreezeLog 并处理退出信号。所有配置使用glags进行指定，不通过配置文件或环境变量进行传入，上传文件连接仍由业务层定位本地副本，再按请求的打开模式创建驱动。随后组装工厂、连接管理器、业务和 RPC 对象。
3. 参考现有服务流程启动 brpc，发现 `fileService` 节点，向 etcd 注册 `dbService` 并启动回收任务。退出时停止本节点的注册续租和新请求接入，等待在途请求结束，再清理连接和下游资源。
4. 在根 CMake 中接入本服务。协议目标使用 `db_service_proto`，可执行目标使用 `db_service`，与现有启停脚本对齐。复用 file、Excel 解析协议、`chat2data_common`、BreezeKit 和所需的固定元数据映射。参考 [文件服务构建](../../svc_fileService/CMakeLists.txt)及 [数据库启动与配置设计](../../docs/数据库子服务.md#5-配置编译和运行)。

## 7. 验证步骤

- 用已有 Google Test 和 CTest 组织业务及 RPC 测试。先使用驱动或下游替身验证请求、结果和错误，再使用独立 MySQL 测试库和 SQLite 临时目录验证真实写入和资源清理。
- 覆盖连接归属、断开与在途请求、SQLite 占用与删除竞争、Excel 整批导入、失败补偿、迟到的旧导入、分页、备份隔离、SQL 拒绝和多轮回滚。

## 依赖库及参考代码

1. 服务通过 [统一驱动接口](../../svc_dbService/dbDriver/database.hpp)操作数据库。构建时链接 `db_driver`，由 [连接参数入口](../../svc_dbService/dbDriver/databaseFlags.hpp)读取 gflags 设置，再交给工厂创建驱动。
2. brpc 和 Protobuf 用于 RPC 与消息。gflags 用于读取启动参数。参考 [文件 RPC 实现](../../svc_fileService/fileServiceImpl.cpp)、[文件服务构建](../../svc_fileService/CMakeLists.txt)和 [协议构建](../../proto/CMakeLists.txt)。
3. etcd 用于服务注册，FastDFS 用于下载 SQLite 原件。参考 [BreezeEtcd](../../../../libSource/cpp-service-kit/source/BreezeEtcd.hpp)、[BreezeRPC](../../../../libSource/cpp-service-kit/source/BreezeRPC.hpp)、[BreezeFDFS](../../../../libSource/cpp-service-kit/source/BreezeFDFS.hpp)和 [文件服务构建器](../../svc_fileService/fileServerBuilder.cpp)。
4. 文件和工作表元数据复用现有 ODB 映射。日志参考 BreezeLog，业务错误沿用公共错误定义。测试使用 Google Test 和 CTest。参考 [文件数据访问](../../svc_fileService/fileData.cpp)、[公共错误定义](../../common/errorHandler.hpp)和 [文件服务测试](../../tests/svc_fileService/fileService_test.cpp)。

---

先阅读`mustRead`目录下的所有文件，了解项目设计的所有情况以及规则，再结合`docs`目录下的数据库子服务.md来，**只实现数据子服务部分（驱动层已经实现）**，并参考其他子服务的hpp写好注释，cpp中配上流程性注释，代码实现应当简单易懂，将可以复用的工具函数放置在Util中合适位置，增强代码的可读性、可复用性。

# AI 子服务

> 启动配置见 [ai.flags 模板](../../config/templates/ai.flags)。本地读取 `config/local/ai.flags`，Compose 只读挂载 `config/docker/ai.flags`。参数表以本地开发环境为例，容器注册地址与凭据按[部署指南](../../deploy/README.md)配置。

AI 子服务负责模型目录、聊天会话、数据问答和结果邮件。Chat2Data 负责判断用户可以操作哪些资源，ModelBridge 负责调用模型及保存会话消息。

## 1. 结构设计

```mermaid
flowchart LR
    Browser["浏览器"] <-->|HTTP / SSE| Gateway["网关"]
    Gateway <-->|brpc / Stream| AI["AI 子服务"]
    File["文件子服务"] <-->|文件关联、会话清理、工作表映射| AI
    AI -->|表结构、样本、SQL、释放 Excel 会话副本| DB["数据库子服务"]
    AI -->|取得已登录用户的邮箱| User["用户子服务"]
    AI -->|发送结果邮件| Notify["通知子服务"]
    AI <-->|C++ SDK| MB["ModelBridge"]
    AI -->|业务会话| MySQL["MySQL"]
    AI -->|单条会话和模型列表缓存| Redis["Redis"]
    MB -->|会话和消息| SQLite["持久化 SQLite"]
    MB -->|模型请求| Model["模型服务"]
```

| 部分          | 职责                                                           |
| ------------- | -------------------------------------------------------------- |
| AI RPC 层     | 解析请求，处理普通 RPC 及消息流，统一业务错误                  |
| AI 会话数据层 | 读写业务会话、归属、资源关联和处理状态                         |
| AI 业务层     | 校验会话和资源，组织数据问答、消息保存及邮件发送               |
| ModelBridge   | 按配置调用兼容 OpenAI、Gemini 或 Ollama 的服务，保存会话及消息 |

## 2. 接口设计

### 2.1 网关和内部 RPC

网关沿用现有路由，先使用 [IsSessionValid](../proto/userService.proto)确认登录状态，再填入可信的 `user_id`。文件子服务的内部调用沿用其已经核对的用户身份。AI 对会话查询、关联、发送和删除统一按 `user_id + chat_session_id` 核对归属。

| AI RPC                     | 调用方                             | 处理内容                                           |
| -------------------------- | ---------------------------------- | -------------------------------------------------- |
| `GetModels`              | 网关 `/api/ai/models`            | 查询可用模型配置                                   |
| `CreateSession`          | 网关 `/api/ai/session/create`    | 建立业务与 ModelBridge 会话，返回同一个聊天会话 ID |
| `GetSessions`            | 网关 `/api/ai/chatSessionLists`  | 查询当前用户已就绪的会话摘要                       |
| `GetSessionHistory`      | 网关 `/api/ai/history`           | 返回可见消息和恢复页面所需的关联信息               |
| `DeleteSession`          | 网关 `/api/ai/delete`            | 删除指定会话和对应消息                             |
| `UpdateSessionFile`      | 文件子服务                         | 为 Excel 会话关联文件                              |
| `DeleteFileChatSessions` | 文件子服务                         | 删除指定用户和文件关联的全部会话及消息             |
| `SendMessage`            | 网关 `/api/ai/sendStreamMessage` | 建立 brpc Stream，流式返回内容或邮件结果           |

- HTTP 场景取值为 `excel`、`db`、`plain`，对应协议中的枚举。
- Excel 使用已关联的文件，DB 使用本轮有效连接和单张表，普通对话省略数据上下文。
- 邮件动作使用已保存的分析，省略数据上下文。
- 业务时间统一用 Unix 毫秒。

### 2.2 流式传输

1. 网关先调用 `brpc::StreamCreate` 发起握手。AI 校验用户身份和会话归属，取得会话操作权后调用 `brpc::StreamAccept`。握手失败时，网关直接返回 JSON 错误。
2. 握手成功后，AI 逐条发送 `SendMessageFrame`。网关联调时把正文转成 `data: {"content":"…","errorCode":0,"errorMsg":""}`，图表通过 `analysisResult` 发给结果分析区。工具开始与结果通过 `toolActivity` 发给聊天区，前端按同一个工具 ID 更新卡片。
3. AI 先保存本轮消息，再发完成帧。网关收到后发送一次 `data: [DONE]`。处理中出错时，网关返回 `errorCode` 和 `errorMsg`，随后结束连接。收到 `[DONE]` 前断开，本轮视为未完成。已保存的回答仍可从历史记录读取。
4. 网关和 AI 保留连接及回调状态，直到关闭处理完成。待发队列设有上限，`StreamWrite` 返回 `EAGAIN` 时，说明发送缓冲区已满，在剩余时间内等待后重试。握手、模型调用和整个回复过程各有超时，网关用 SSE 注释保持连接。关闭后停止后续步骤，已发出的 ModelBridge 请求可能继续到返回或超时。
5. 同一会话一次处理一轮发送。回答期间再次发送、关联文件或删除会话，会返回 `AI_SESSION_BUSY`，用户可以稍后重试。发送消息、创建或删除会话、发送通知，每次操作由网关发起一次调用，再按结果决定后续处理。

### 2.3 错误约定

响应回传 `request_id`，成功码为 0。下游先检查 RPC 状态和请求 ID，再核对业务结果。实现阶段在公共错误码中登记以下内容。

| 错误码                         | 用途                             |
| ------------------------------ | -------------------------------- |
| `600 AI_INVALID_INPUT`       | 场景、消息或参数格式错误         |
| `601 AI_SESSION_UNAVAILABLE` | 会话不存在、归属不符或处于删除中 |
| `602 AI_SESSION_BUSY`        | 会话正在处理另一个操作           |
| `603 AI_MODEL_UNAVAILABLE`   | 模型配置已停用或不可用           |
| `604 AI_DATA_UNAVAILABLE`    | 文件、连接或选定的表不可用       |
| `605 AI_QUERY_REJECTED`      | 查询计划或执行目标违反本轮范围   |
| `606 AI_MODEL_FAILED`        | 模型请求或回复失败               |
| `607 AI_DEPENDENCY_FAILED`   | 下游服务调用失败                 |
| `608 AI_PERSISTENCE_FAILED`  | 会话状态或消息未能保存           |
| `609 AI_WRITE_RESULT_UNKNOWN` | 缺少本次写入回执，需核对工作副本 |

日志记录请求 ID、会话 ID、阶段和错误码。模型配置凭据、查询结果和历史正文留在对应数据边界内。

## 3. 数据设计

### 3.1 业务表与模型会话

| 位置                      | 保存内容                                                                      |
| ------------------------- | ----------------------------------------------------------------------------- |
| MySQL `tbl_chatSession` | 用户归属、会话类型、模型展示名快照、Excel 文件关联、DB 展示信息及会话处理状态 |
| ModelBridge `sessions`  | 同一个会话 ID、用户、模型配置 ID、标题、时间和会话版本                        |
| ModelBridge `messages`  | 按顺序保存的可见对话，分析回答可以同时保存结构化结果                          |

MySQL 会话 ID 用 `VARCHAR(128)` 保存 SDK 生成的前缀 ID。普通 `user_id` 和业务文件 ID 沿用 32 字符定义。按用户及状态获取列表，按用户及文件查找批量清理对象。文件元数据由文件子服务删除。Redis 沿用单条会话缓存，列表以 MySQL 为准，消息历史由 ModelBridge 提供。 [业务聊天会话表](数据库设计.md#133-业务聊天会话表) · [聊天会话缓存策略](数据库设计.md#225-聊天会话缓存策略)

DB 历史中的 `dbConnectionInfo` 是可选展示字符串，例如 `{"tableName":"sales"}`。表名来自本轮已经核实的目标。继续提问时使用当前有效连接，失效时由用户重新选择连接。数据库密码、连接配置和短期连接 ID 仅留在当前连接链路。

### 3.2 创建、列表和删除

1. 创建时用 `modelBridge::SessionManager::generateSessionId` 生成同一个 ID。MySQL 先提交 `creating`，再通过 `DataManager::createSession(const Session &)` 用该 ID 保存 SDK 会话，成功后将 MySQL 记录置为 `ready`。用这两个现成的 SDK 接口可以在写入 SQLite 前把 ID 记录下来。
2. 列表以业务表中该用户的 `ready` 记录为范围，与 `getSessions(userId)` 的摘要按 ID 合并，按活动时间倒序、ID 升序排列。SDK 摘要没有消息，从对应 `getMessages` 序列计算可见消息数和首条用户消息摘要。标题为空时，用首轮已保存用户消息的前 20 个 Unicode 字符填写，标题写入遇到失败时列表也可从该消息派生显示。读取历史保留 SDK 原始顺序。
3. 删除时在会话行锁内先清 Redis 缓存，再将 MySQL 状态改为 `deleting`。单条会话回填使用同一行锁，只回填 `ready` 记录。单独删除已关联文件的 Excel 会话时，先提交删除状态并调用 `ReleaseExcelSession` 释放副本。资源清理成功后调用 SDK 删除会话和消息，再执行 MySQL 删除，等待 500 毫秒后第二次清除缓存并提交删除事务。

### 3.3 Excel 文件关联

- 首次关联和同文件重试使用文件子服务的入口。AI 在会话操作锁内、同一 MySQL 事务中核对业务会话和该文件行的归属、`xlsx` 类型及 `ready` 状态，再写关联。文件子服务已在调用前释放文件行锁。已有对话的 Excel 会话以原文件为数据范围，用户换文件时新建会话。
- 接通时，网关转发现有文件关联路由，文件子服务接上两个 AI 调用，并将 `HandleFileChatSessionMap` 的聊天会话 ID 上限由 32 改为 128。
- 文件删除先把文件标为删除中，阻止该文件被重新绑定，再调用 `DeleteFileChatSessions`。AI 按 `user_id + file_id` 找到 `ready` 和 `deleting` 的 Excel 会话。取得每个会话的操作锁后重新确认关联，跳过已移除或已换绑的会话，批量删除只清理聊天会话及消息，文件下的副本交给后续整文件清理。遇到忙状态可按原文件 ID 重试。待剩余会话全部清理后，文件子服务再请求 `DropTableExcel` 清理导入表和备份，并删除原件。
- 「我的文件」继续通过现有接口显示已就绪记录。接通 Excel 删除时，页面按账号在当前浏览器保留待重试的原文件 ID，刷新后仍可调用原有 `DeleteFile` 继续清理。删除完成后移除待重试项。

## 4. 消息处理

```mermaid
sequenceDiagram
    participant UI as 浏览器
    participant G as 网关
    participant A as AI 子服务
    participant D as 数据库子服务
    participant M as ModelBridge
    UI->>G: 发送问题
    G->>A: 鉴权后建立 Stream
    A->>D: 读取授权表结构和样本
    A->>M: 生成单表读写计划
    alt 查询
        A->>D: 执行查询
        A->>M: 根据查询结果生成总结
        M-->>A: 正文增量
    else 新增、更新或删除
        A-->>G: 返回待确认操作并结束本轮
        G-->>UI: 展示待确认操作
        UI->>G: 确认执行
        G->>A: 转发确认消息
        A->>D: 在工作副本执行已确认的写入
        D-->>A: 返回实际影响行数
    end
    A-->>G: 正文帧
    G-->>UI: SSE
    A->>M: 按顺序追加一轮可见问答
    A-->>G: 分析结果和完成帧
    G-->>UI: 结果与 DONE
```

### 4.1 获取数据和执行查询

- **Excel** · 根据业务会话的 `file_id` 调用 `GetWorksheetDBTables` 取得实际表名。只有一张表时直接使用。多表时，携带相同登录会话、用户和文件 ID 调用 `PreviewExcel`，省略 `sheet_name`，使用 `page_number = 1` 和 `page_size = 1`。这两个接口从同一份已就绪文件映射按工作簿顺序读取，核对数量后按顺序将工作表原名与实际表名配对。模型结合本轮问题和近期可见对话从名单选一张，有歧义时请用户补充。后续调用携带 `excel_default`、用户 ID、业务文件 ID 和完整聊天会话 ID。
- **DB** · 通过 `ListTables` 确认当前连接的归属和本轮选中的表。对话改用另一连接或表时，以本次核实的表重新准备上下文。
- 查询准备使用 `GetTableStruct` 和 `GetSampleData`。默认取 5 行，结构和样本取自当前范围内的工作副本或原表。模型输出操作类型、列和条件。查询还可以包含聚合、分组、排序和图表列。查询和更新支持按行计算，可组合列、常量、四则运算、取余及数值、文本和空值处理函数。更新和删除须有明确的筛选条件，支持 IN 和 BETWEEN。确认前展示筛选范围和写入值或公式。仅讨论已有结果时，模型可以直接回答。
- 在 Excel 和 DB 场景支持单表 `SELECT`、`INSERT`、`UPDATE`、`DELETE`。AI 根据已授权的表和列构造单条 SQL，用 `params` 传值，按读写类型使用 `SQLValidator`，再调用现有 `ExecuteSQL`。查询直接执行，新增、更新和删除在用户确认后作用于工作副本。表结构修改和跨表操作超出现有数据库服务的执行范围。 [数据库支持的 SQL](数据库子服务.md#351-sql-校验范围)
- Provider 的工具列表保持为空。输入中的表内容属于待处理数据，`DatabaseRow.nulls` 用于区分 SQL 空值和空字符串。

### 4.2 ModelBridge 调用与消息落库

1. 进程创建一份 `DataManager`，注入一份 `SessionManager`。根据 `ModelConfig.model.protocol` 选择 SDK 已有 Provider 实现，使用 `initialize` 配置调用。把近期可见对话按角色整理为文本，与原始问句一并传入本轮调用。规划阶段使用普通 `sendMessage`，消费完整结构化结果。总结阶段使用 `sendMessageStream` 推送正文增量。
2. 每轮使用请求独占的 Provider，持久会话由 AI 显式提交。使用临时 Provider 处理内部提示词、采样及 SQL 结果，持久会话只追加原始问句和最终可见回答。先生成消息 ID，再通过 `SessionManager::addMessages` 携带读到的会话版本一次保存。保存成功后，完成帧携带已保存的助手消息 ID。SDK 的 `done` 回调只表示模型调用结束，网关的 `[DONE]` 由 AI 的提交结果决定。
3. 图表由查询结果的列和实际数值生成。首版支持 `bar`、`pie`，图表点为 `{name, value}`。结果受分页或行数上限限制时，按实际查询结果说明统计口径。Excel 和 DB 会话中的助手消息 `content` 统一保存为 JSON，正文放在 `content` 字段。完成数据分析时同时写入 `analysisResult`，没有合适图表时该字段的列表为空。历史从中拆出正文和结果。普通对话保存文本。SDK 的工具字段和协议原始数据保留其原有语义。
4. 普通对话使用同一套发送、保存与终止规则，省去数据查询。模型或数据调用失败时结束本轮，历史保留此前已经完成的对话。首次可见回答完成后计算标题，时间由 SDK 的消息追加更新。

### 4.3 发送结果邮件

1. 用户在对话中明确要求发送分析时，AI 为该次模型调用注册 `send_latest_analysis_email`，由模型决定是否调用。
2. AI 从当前会话找最近一次已保存的数据分析，使用 `GetUserInfo(session_id)` 获取注册邮箱并核对返回的用户 ID。服务将可见结果转为 HTML，主题取会话标题，发送时调用现有 `NotifyService.SendEmail`。
3. 开始调用时发送工具名称及用途。拿到结果后保存到本轮历史，再发送投递状态和耗时。仅请求发邮件时也保存对应问答和工具记录。超时且结果未知时提示用户核对邮箱，同一轮工具重复调用复用首次结果。

### 4.4 数据修改与副本清理

1. AI 子服务核对模型提交的写入计划，在对话里列出待修改的表、操作、条件和写入值，并给出计划编号。确认预览直接展示中文，保留字符串引号，便于核对实际写入值。用户用现有发消息接口提交 `确认执行 <计划编号>`。AI 子服务在调用模型前处理这条确认消息，并按用户、登录会话、聊天会话及保存的数据范围匹配原计划。DB 场景还需核对当前连接和所选表。
2. AI 子服务在进程内为每个聊天会话保留一项待确认操作。确认时在会话操作锁内取出并消费该计划，再通过 `ExecuteSQL` 执行一次。提交其他问题、切换数据范围、会话删除或 AI 进程重启后，需要重新生成计划。执行结果未知时提示先查看副本，再决定是否重新发起操作。
3. 数据库服务第一次写入时从原表创建工作副本，后续查询和修改优先使用同一份副本。返回的 `affected_rows` 用于在对话区显示实际影响行数。DB 页沿用原表和备份表切换。Excel 文件预览继续展示原始工作表，需要查看修改结果时，在当前会话中查询工作副本。`analysisResult` 继续承载查询结果图表。
4. 单独删除已关联文件的 Excel 会话时，AI 从业务记录取得 `user_id`、`file_id` 和 `chat_session_id`，携带 `request_id` 调用 `ReleaseExcelSession`。调用失败返回 `607 AI_DEPENDENCY_FAILED`，保留 `deleting` 记录和历史消息。再次删除或启动恢复时按原范围重试，释放成功后再清理消息和会话。删除整个 Excel 文件时继续由 `DropTableExcel` 清理该文件的导入表和全部副本。普通 DB 副本随数据库连接回收。 [数据库资源释放](数据库子服务.md#36-ai-上下文与资源释放)

## 5. 程序主流程

AI 进程沿用现有子服务的启动与退出流程。

1. `main.cpp` 通过 gflags 读取启动参数，配置 BreezeLog，注册 `SIGINT` 和 `SIGTERM` 处理函数。
2. `main.cpp` 组装 `AIServerConfig`，由 [AIServerBuilder](../svc_aiService/aiServer.cpp) 加载模型配置并初始化 MySQL、Redis 和 ModelBridge。MySQL 保存业务会话，Redis 提供缓存，ModelBridge 打开服务专用的 SQLite 文件。
3. 通过 etcd 发现文件、数据库、用户和通知节点，再处理未完成的创建和删除。存在待释放的 Excel 会话时，数据库节点需要在 AI 恢复前就绪。恢复完成后启动 brpc 监听并注册 AI 节点。
4. 收到退出信号后，主线程退出等待循环，`AIServer` 析构时停止续租和监听，通过 `Drain()` 等待回复和关闭回调完成，再释放服务发现、数据库和 ModelBridge 对象。

注册键使用 `/aiService/节点标识`，值为网关与文件子服务可访问的 RPC 地址。 [文件服务生命周期](../svc_fileService/fileServer.cpp) · [网关启动配置](../svc_gatewayService/main.cpp)

## 6. 配置、编译和运行

### 6.1 启动参数规划

| 参数或配置                                                                     | 规划值或来源                                            | 说明                                                                                      |
| ------------------------------------------------------------------------------ | ------------------------------------------------------- | ----------------------------------------------------------------------------------------- |
| `--ai_db_address` | 空 | 默认发现数据库节点。指定地址时，查询、写入和 `ReleaseExcelSession` 统一使用该节点 |
| `--ai_port`                                                                  | `9006`                                                | brpc 监听端口                                                                             |
| `--ai_service`、`--ai_address`                                             | `aiService`、空值时使用 `dev-env-service:<ai_port>` | etcd 注册名及调用方可达的地址                                                             |
| `--registry_address`                                                         | `http://dev-etcd:2379`                                | 服务注册与发现使用的 etcd 端点                                                            |
| `--file_service`、`--db_service`                                           | `fileService`、`dbService`                          | 取得 Excel 工作表和执行数据库查询                                                         |
| `--user_service`、`--notify_service`                                       | `userService`、`notifyService`                      | 查询用户邮箱和发送结果邮件                                                                |
| `--mysql_host`、`--mysql_port`、`--mysql_database`                       | `dev-mysql`、`3306`、`chat2data`                  | 业务会话库                                                                                |
| `--redis_host`、`--redis_port`、`--redis_db`                             | `dev-redis`、`6379`、`0`                          | 单条会话和模型列表缓存                                                                    |
| `--mysql_user`、`--mysql_password`、`--redis_user`、`--redis_password` | 部署时指定                                              | MySQL 和 Redis 的账号及密码                                                               |
| `--ai_state_directory`                                                       | `ai-service-state`                                    | 持久化目录，ModelBridge 数据库位于其中的 `modelbridge.db`                               |
| `--ai_model_config` | 当前工作目录下的 `ai-models.json` | 服务端模型配置文件，可按部署需要覆盖路径 |
| 握手、模型调用、整轮回复超时                                                   | 按部署环境设置                                          | 握手和整轮时限由网关与 AI 子服务配合，单次模型调用时限使用 `ModelConfig.timeoutSeconds` |
| `--log_level`                                                                | `info`                                                | BreezeLog 日志级别                                                                        |

模型配置按 `ModelConfig` 提供稳定的 `configId`、协议、模型名、展示信息和服务地址。需要认证的模型从配置的 `apiKey` 读取密钥。Redis 回填与失效继续按已有缓存策略处理。 [ModelBridge 配置字段](../../../libSource/ModelBridge/SDK/include/Common.hpp) · [缓存设计](数据库设计.md#22-缓存策略)

**模型配置示例**

将 [ai-models.example.json](../svc_aiService/ai-models.example.json) 复制为启动目录中的 `ai-models.json`。服务启动时加载 `models` 数组。示例预置本地 Ollama、DeepSeek、阿里云百炼 Qwen、PackyCode GPT 和 Gemini。端点和模型 ID 已填写；云端模型只需将 `apiKey` 占位符替换为自己的密钥，不使用的条目可以删除。

- `configId` 在模型列表中唯一，历史会话用它找到原模型。保留已使用的配置 ID。
- `baseUrl` 填 AI 进程能访问的服务根地址。示例假定 Ollama 与 AI 在同一运行环境。Ollama 在宿主机而 AI 在容器内时，填容器能访问的宿主机地址和端口。
- `model.protocol` 使用 `ollama`、`openai` 或 `gemini`。`model.modelName` 填服务实际提供的模型 ID 或标签。`displayName` 和 `description` 用于界面展示。
- `timeoutSeconds` 是单次模型请求的超时秒数。整轮回复时限另由 `--ai_reply_timeout_ms` 设置。
- 本地 Ollama 可将 `apiKey` 留空。需要认证时，把真实密钥填入本地 `ai-models.json`。兼容 OpenAI 的服务在 `baseUrl` 中填写版本前缀，例如 `https://api.example.com/v1`，具体请求路径由 ModelBridge 拼接。
- PackyCode 配置使用 `https://cf.api.fan/v1` 和 `gpt-5.5`。请使用允许第三方 OpenAI 兼容客户端调用的令牌组，并在 PackyCode 控制台启用对应 GPT 路由；仅限 Codex 客户端的令牌组不适用于本服务。

### 6.2 编译与启动

当前 CMake 已提供 `ai_service_proto`、`ai_entities` 和 `ai_schema`。在开发容器中可以编译协议及 ODB 映射，并生成 AI 建表脚本。 [协议构建配置](../proto/CMakeLists.txt) · [ODB 构建配置](../data/CMakeLists.txt)

```bash
cd /home/dev/workspace/chat2data-cpp/chat2data
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --target ai_service_proto ai_entities ai_schema
```

`ai_service` 链接 `ModelBridge::modelbridge_sdk`、业务会话 ODB 映射和各下游协议库。构建时使用 ModelBridge 发布包配套的 cpp-httplib 头文件。 [ModelBridge 源码构建说明](../../../libSource/ModelBridge/Release/README.md)

独立运行前按建表文档准备 `tbl_chatSession`，确认 MySQL、Redis 与所配置的模型地址可达。监听端口须允许网关和文件服务访问，重启时继续使用同一持久化目录。 [数据库建表操作](数据库建表操作.md)

```bash
cmake --build build --target ai_service
cp -n svc_aiService/ai-models.example.json ai-models.json
# 填写当前目录中的 ai-models.json，再启动服务。
./build/svc_aiService/ai_service
```

在项目根目录运行 `./start_services.sh` 可按顺序启动各服务。脚本通过 `--flagfile` 加载 ai.flags，由其中的 `--ai_model_config` 指向模型文件。

## 7. 测试

### 7.1 现有检查

协议和 ODB 通过 §6.2 的目标验证。文件和数据库现有用例覆盖多工作表预览、表查询和文件清理流程。网关用例检查登录参数，[浏览器联调](../wwwroot/tests/ai-integration.mjs)验证真实模型对话、文件关联、结果图表和副本写入。 [文件服务测试](../tests/svc_fileService/fileService_test.cpp) · [数据库服务测试](../tests/svc_dbService/dbService_test.cpp) · [网关测试](../tests/svc_gatewayService/gateway_test.cpp)

```bash
cmake --build build --target ai_service_test file_service_test db_service_test gateway_test
ctest --test-dir build --output-on-failure \
  -R '^(ai_service_test|file_service_test|db_service_sqlite|db_service_mysql|GatewayHttpTest[.]UnimplementedFileAndAiRoutesHavePlaceholders)$'
```

[AI 用例](../tests/svc_aiService/aiService_test.cpp)验证单条会话删除、释放失败后恢复、整文件批量清理和多工作表追问。数据库用例通过真实 brpc 和 MySQL 检查同一文件下两个会话的副本隔离及重复释放。

从项目根目录手动运行真实模型测试时，将当前目录 `ai-models.json` 的首项设为可访问的 Ollama 模型，例如 `qwen3.8:27b-mlx`。模型实际回答普通对话中的追问，生成读写计划和总结，并决定是否调用邮件工具。测试使用固定的业务数据和通知替身，邮件仅记录在测试进程内。

```bash
build/svc_aiService/ai_service_test --gtest_also_run_disabled_tests \
  --gtest_filter='AIServiceTest.DISABLED_Ollama*'
```

### 7.2 测试规划

常规测试通过 Google Test 和 CTest 运行，使用隔离的 MySQL 测试表、Redis 测试数据和临时 ModelBridge SQLite 文件。默认使用模型和通知替身，便于固定输入和结果。

| 场景       | 验证内容                                                                                               |
| ---------- | ------------------------------------------------------------------------------------------------------ |
| 模型与缓存 | 获取模型列表、配置变更后的缓存失效、单条会话回填和删除后失效                                           |
| 普通会话   | 两个用户分别创建会话，发送消息、查看历史，重启后能继续查看                                             |
| Excel 问答 | 上传多工作表文件，用完整会话 ID 绑定。选表后验证查询结果和图表，确认后在该会话的副本上新增、更新和删除 |
| 数据库问答 | 分别连接 MySQL 和 SQLite，验证查询、确认写入及原表和副本预览。断开后可重新选择连接                     |
| 写入确认   | 确认前查看计划，确认后核对影响行数。重复确认只执行一次，切换数据范围后重新生成计划                     |
| 流式回复   | 正文按顺序到达，消息保存后发一次完成标记。生成失败或断开时，页面和历史显示实际处理结果                 |
| 删除与邮件 | 删除一个 Excel 会话时只释放它的副本，删除整个文件时清理所有关联会话及副本。核对清理重试和结果邮件内容  |

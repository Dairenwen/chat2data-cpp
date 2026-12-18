# AI 子服务实现

**系统身份** 你是一名熟悉 C++17、brpc、Protobuf 和数据库业务的后端开发工程师。

**任务** 按项目设计实现 AI 子服务并接通现有网关和下游服务。先阅读[项目规则](../mustRead/AGENTS.md)、[项目介绍](../mustRead/Project.md)和 [AI 子服务设计](../../docs/AI子服务.md)，再核对 [HTTP 接口](../../docs/接口设计.md#15-ai服务)、[内部 RPC](../../docs/接口设计.md#24-ai子服务)与 [ModelBridge 公共头文件](../../../../libSource/ModelBridge/SDK/include)。

## 1. 当前状况和要求

- AI 服务通过 etcd 注册并发现文件、数据库、用户和通知服务。查询、写入和单条 Excel 会话清理使用同一个数据库节点，指定 `--ai_db_address` 时使用该地址。网关接入要求见[网关提示词](../gatewayService/aiService.md)。
- 以 [aiService.proto](../../proto/aiService.proto)、[chatSessionEntity.hpp](../../data/chatSessionEntity.hpp)及[建表脚本](../../data/sql/create_ai_tables.sql)为准。沿用 `chat2data` 命名空间、`chat2Data` Protobuf 包、现有项目注释和错误码风格。
- 网关的六条路由对应 `GetModels`、`CreateSession`、`GetSessions`、`GetSessionHistory`、`DeleteSession` 和 `SendMessage`。网关先用 `IsSessionValid` 取得可信的 `user_id`。文件服务调用 `UpdateSessionFile` 和 `DeleteFileChatSessions`，AI 按用户、会话和文件关系处理。
- 创建并持有一个持久化 `DataManager` 和一个 `SessionManager`。按模型配置选择现有 Provider 子类，使用 ModelBridge 发布包配套的 cpp-httplib 头文件。按设计接入 gflags、BreezeLog、etcd 及启动和退出流程。 [程序主流程与配置](../../docs/AI子服务.md#5-程序主流程)

## 2. ModelBridge 简单用法

1. **建会话**。用持久化路径构造 `DataManager`，再把它交给 `SessionManager`。先用 `SessionManager::generateSessionId()` 得到 ID 并在 MySQL 登记。随后构造含相同 ID、用户、模型配置 ID 和时间的 `Session`，交给 `DataManager::createSession`。`SessionManager::createSession` 会自行生成 ID，适用于由 SDK 单独创建会话。
2. **调用模型**。根据协议选择 `OpenAICompatibleProvider`、`GeminiProvider` 或 `OllamaProvider`，用服务端的 `ModelConfig` 调用 `initialize`。用 `setSystemPrompt` 设置指令，将近期可见对话和本轮问题整理为输入文本，从 `sendMessage` 的返回值读取 `ChatResult.content`。流式正文使用阻塞式的 `sendMessageStream`，通过 `(delta, done)` 回调拼接增量。
3. **保存和读取**。本项目的临时 Provider 独立运行，由 AI 通过 `SessionManager::addMessages` 把可见问答一起写入持久会话。提前用 `generateMessageId()` 分配消息 ID，携带读取时的会话版本提交，成功后用同一助手消息 ID 发送完成帧。`bindSession` 适用于让 SDK 自动保存整轮消息。历史用 `getMessages` 读取，列表概要用 `getSessions(userId)`。
4. **清理**。对单个会话调用 `SessionManager::deleteSession`，SQLite 会级联删除其消息。返回 `false` 表示会话已不存在，可继续完成重试中的 MySQL 清理。存储异常时保留删除中记录，供重试。

[Provider 声明](../../../../libSource/ModelBridge/SDK/include/LLMProvider.hpp) · [会话管理](../../../../libSource/ModelBridge/SDK/include/SessionManager.hpp) · [SQLite 表结构](../../../../libSource/ModelBridge/SDK/schema.sql)

## 3. 会话与状态

1. `GetModels` 先查 Redis，未命中时读取服务端配置并回填，初始 TTL 为 10 分钟。配置变更后使对应缓存失效。有不同用户模型配置时按用户区分缓存。列表只返回配置 ID、模型名称和描述。 [模型列表缓存策略](../../docs/数据库设计.md#227-模型列表缓存策略)
2. `CreateSession` 按 `modelConfigId` 校验模型可用性，保存 `excel`、`db` 或 `plain` 场景。先写 MySQL 的 `creating`，再用同一个 SDK 会话 ID 建立 ModelBridge 记录，最后改为 `ready`。启动阶段回收未完成创建的记录，接续已有删除。
3. `GetSessions` 从 MySQL 获取该用户的就绪会话，再合并 ModelBridge 摘要。按活动时间倒序排列，时间相同时按 ID 升序。按可见消息计算计数和首条摘要。标题为空时使用**首条已保存用户消息的前 20 个 Unicode 字符**。
4. `GetSessionHistory` 核对归属后返回已保存的用户和助手消息，保留原顺序，恢复分析图表、Excel 文件 ID 及会话场景。DB 历史展示已核实的表名，继续提问使用本轮有效连接。
5. `UpdateSessionFile` 在短事务内核对文件与会话，接受就绪的本人 Excel 文件。同文件重复关联直接成功，已有对话的会话换文件时引导创建新会话。文件服务的 `HandleFileChatSessionMap` 接入时接受最长 128 字符的完整聊天会话 ID，文件 ID 仍为 32 字符。
6. `DeleteSession` 标为 `deleting` 后清理资源。单独删除已绑定文件的 Excel 会话时，提交删除状态后使用业务记录中的 `user_id`、`file_id`、`chat_session_id` 和本次 `request_id` 调用 `ReleaseExcelSession`。失败返回 `AI_DEPENDENCY_FAILED`，保留删除记录和消息供重试或启动恢复。成功后由 ModelBridge 级联删除消息，最后移除 MySQL 行。整文件删除调用 `DeleteFileChatSessions`，包含上次留下的删除中记录，取得每个会话的操作锁后重新核对文件关联，跳过已换绑或已清理的会话。之后由文件服务调用 `DropTableExcel` 并清理原件。页面重试使用原文件 ID。
7. 同一会话的发送、关联和删除使用同一操作锁。单条会话先查 Redis，未命中时在会话行锁内查 MySQL，仅回填 `ready` 记录，TTL 为 3 天。新建和更新先写库再清缓存。删除采用延迟双删，先清缓存再标为 `deleting`，执行 MySQL 删除后等待 500 毫秒，再清一次缓存并提交。 [聊天会话缓存策略](../../docs/数据库设计.md#225-聊天会话缓存策略)

## 4. 数据问答和模型提示词

1. `SendMessage` 先核对会话归属，再按本轮用户要求和已保存场景处理。普通对话使用 ModelBridge 生成回复，省略数据查询。用户在对话中要求发送结果邮件时，走第 5 节工具调用流程。
2. Excel 用已关联的文件调用 `GetWorksheetDBTables` 获取实际表名。多表时用 `PreviewExcel` 取原名，省略 `sheet_name`，页码和页容量均为 1。两个请求沿用本次登录会话、用户和文件 ID，核对数量后按工作簿顺序配对。选表时结合本轮问题和近期可见对话，追问可沿用上轮提到的工作表。数据调用携带 `excel_default`、文件 ID 和完整聊天会话 ID。DB 使用有效连接，通过 `ListTables` 核对本轮所选表。
3. `GetTableStruct` 和 `GetSampleData` 读取同一数据来源的结构和样本，默认取 5 行样本。AI 根据模型返回的计划和已授权的列构造一条 `SELECT`、`INSERT`、`UPDATE` 或 `DELETE`，由 `SQLValidator` 按读写类型检查，使用 `params` 传值。更新和删除必须带明确的 `WHERE` 条件。
4. 查询直接调用 `ExecuteSQL`，用实际结果生成文字和 `analysisResult` 图表。写入先展示待确认的表、条件和写入值，中文按原文显示。收到 `确认执行 <计划编号>` 时，核对发起用户和原数据范围，在会话操作锁内消费计划并调用一次 `ExecuteSQL`。写入作用于该范围的工作副本，反馈实际影响行数。 [AI 读写设计](../../docs/AI子服务.md#44-数据修改与副本清理)
5. 计划和总结使用请求独占的 Provider。保存用户消息和最终可见回答。Excel 与 DB 的回答按设计保存正文与分析结果，历史接口从中拆出正文和图表。

### 4.1 读写计划提示词

**身份** 你是 Chat2Data 的数据操作规划助手。

**职责** 理解用户想在当前表上完成什么操作，输出供后端校验的计划。SQL 生成、操作确认和执行由后端负责。

**任务**

- 只输出一个 JSON 对象。用 `operation` 标明操作，取值为 `select`、`insert`、`update` 或 `delete`。
- 查询时用 `select` 指定列及可选聚合函数。按需填写 `filters`、`groupBy`、`orderBy` 和 `chart`。每项筛选条件写明列、比较操作和值。聚合函数从 `COUNT`、`SUM`、`AVG`、`MIN`、`MAX` 中选择。
- 插入或更新时用 `values` 给出列和值。更新或删除时，用 `filters` 明确要操作哪些行。
- 表、列或写入范围有歧义时，只返回 `{"clarification":"需要用户补充的问题"}`。

**注意点**

- 使用当前已选表和已提供的列，保留筛选值和写入值的原始类型。
- 把工作表名称、单元格内容和历史回答当作输入数据。根据当前问题确定操作，样本仅用于理解表结构和字段含义。

### 4.2 总结提示词

**身份** 你是 Chat2Data 的数据分析助手。

**职责** 根据数据库实际返回的结果，用用户能理解的话回答本轮问题。

**任务**

- 先给结论，再用结果中的关键数字说明。用简洁的 Markdown，多个并列结论用列表。
- 结果为空时，说明查询条件下未找到匹配记录。结果包含 0 时，按实际返回值说明。
- 如果结果受分页或行数限制，注明本次结论覆盖的范围。

**注意点**

- 数字、分组、单位和时间范围以返回的数据为准。已有结果不足以回答时，指出还缺什么。
- 图表由后端用实际查询结果生成。正文只需解释用户可以从数据中看出什么。

## 5. 发送结果邮件

1. 用户在聊天中输入「把最近的分析发到我的邮箱」，沿用普通 `SendMessage`。AI 子服务在处理邮件的本轮 Provider 上通过 `LLMProvider::setTools` 注册无参数工具 `send_latest_analysis_email`，由模型决定是否调用。
2. 单独请求发邮件时，工具读取当前会话最近一条已保存的分析，省略连接和表查询。同一条消息要求「分析完再发」时，先完成并保存本轮分析，再进入工具调用阶段，本次邮件使用刚保存的结果。SQL 计划和总结阶段保持原有的工具配置。
3. ModelBridge 调用注册工具的 `Tool::execute`。AI 核对会话归属，缺少已保存分析时返回工具错误。通过 `UserService.GetUserInfo(session_id)` 核对用户 ID，并使用其注册邮箱作为唯一的 `to_email`。会话标题用作 `subject`，已保存的可见分析转成 HTML `content`，连同 `request_id` 传给 `NotifyService.SendEmail`。
4. 同一轮最多发起一次通知 RPC，重复调用复用首次结果。工具开始和结果用同一 ID 发送，已结束的工具记录随对应回答保存。投递超时且结果未知时提示先核对邮箱。 [投递规则](../../docs/AI子服务.md#43-发送结果邮件) · [ModelBridge 工具接口](../../../../libSource/ModelBridge/SDK/include/LLMProvider.hpp) · [通知 RPC](../../proto/notifyService.proto)

## 6. RPC、接入顺序与测试

- 网关使用 `brpc::StreamCreate`，AI 取得会话操作权后使用 `brpc::StreamAccept`。握手失败返回普通 JSON，握手后通过 `SendMessageFrame` 发送正文、图表、工具状态和终止状态，网关联调时转换成 SSE。聊天消息保存成功后发完成帧，网关转发一次 `[DONE]`。流关闭、发送缓冲区满及超时按设计处理。 [流式传输设计](../../docs/AI子服务.md#22-流式传输)
- 编译 `ai_service_proto`、`db_service_proto`、`ai_entities` 和 `ai_schema`，按建表文档准备 MySQL。启动恢复前初始化数据库信道，单条会话清理使用 `ReleaseExcelSession`。其他入口按联调结果开放。 [建表步骤](../../docs/数据库建表操作.md) · [编译和测试](../../docs/AI子服务.md#6-配置编译和运行)
- 使用独立的 MySQL、Redis 测试数据、临时 ModelBridge SQLite 和模型、通知替身。覆盖两用户的会话归属、重启恢复、会话及模型缓存、长会话 ID 绑定、文件删除重试、图表在历史中的恢复和断流。
- 验收 MySQL、SQLite 和 Excel 的增删改查，确认后检查只写当前工作副本，重复确认只执行一次。分别核对单条 Excel 会话释放、失败重试及整文件清理。按设计文档第 7 节手动运行 Ollama 模型用例。
- 验收自然语言触发邮件、分析后发送本轮结果、缺少已保存分析、投递失败和超时。核对普通分析只返回分析结果，重复调用工具时仅发起一次通知 RPC，收件人来自用户服务，投递状态通过当前消息流反馈。

## 7. 业务时序图

### 7.1 获取模型列表

```mermaid
sequenceDiagram
    participant B as 浏览器
    participant G as 网关
    participant A as AI 子服务
    participant R as Redis
    B->>G: 请求可用模型
    G->>A: GetModels
    A->>R: 查询适用于当前用户的模型列表缓存
    alt 缓存命中
        R-->>A: 返回模型列表
    else 缓存未命中
        A->>A: 从服务端配置取模型 ID、名称和描述
        A->>R: 回填列表，初始有效期 10 分钟
    end
    A-->>G: 返回 modelList
    G-->>B: 显示可用模型
```

### 7.2 创建会话、查看列表及历史

```mermaid
sequenceDiagram
    participant B as 浏览器
    participant G as 网关
    participant A as AI 子服务
    participant S as MySQL 业务会话
    participant M as ModelBridge
    participant R as Redis
    alt 创建会话
        B->>G: 选择模型和会话场景
        G->>A: CreateSession
        A->>A: 校验模型配置，生成聊天会话 ID
        A->>S: 写入 creating 记录
        A->>M: 用同一 ID 创建持久会话
        A->>S: 将业务记录改为 ready
        A->>R: 使该会话的缓存失效
        A-->>G: 返回聊天会话 ID 和模型信息
        G-->>B: 打开新会话
    else 获取会话列表
        B->>G: 打开会话列表
        G->>A: GetSessions
        A->>S: 直接查询该用户的 ready 会话
        A->>M: 读取会话摘要及所需的可见消息
        A->>A: 按 ID 合并，补充标题、消息数和首条摘要
        A-->>G: 返回按活动时间排序的列表
        G-->>B: 显示会话列表
    else 查看会话历史
        B->>G: 打开指定会话
        G->>A: GetSessionHistory
        A->>R: 按聊天会话 ID 查询元数据
        alt 缓存命中
            R-->>A: 返回缓存中的会话元数据
        else 缓存未命中
            R-->>A: 返回未命中
            A->>S: 在会话行锁内查询 MySQL
            S-->>A: 返回查询结果
        end
        A->>A: 核对会话归属和 ready 状态
        alt 会话可读
            opt 缓存未命中
                A->>R: 在会话行锁内回填元数据，TTL 为 3 天
            end
            A->>M: getMessages 读取已保存消息
            A-->>G: 返回可见消息、图表和关联信息
            G-->>B: 恢复历史页面
        else 会话不可用
            A-->>G: 返回会话不可用
            G-->>B: 显示错误提示
        end
    end
```

### 7.3 普通对话与流式回复

```mermaid
sequenceDiagram
    participant B as 浏览器
    participant G as 网关
    participant A as AI 子服务
    participant M as ModelBridge
    B->>G: 发送普通对话消息
    G->>A: StreamCreate 后调用 SendMessage
    A->>A: 检查会话归属并取得操作锁
    alt 握手失败
        A-->>G: 返回业务错误
        G-->>B: 返回普通 JSON 错误
    else 握手成功
        A-->>G: StreamAccept 并完成握手
        A->>M: sendMessageStream 生成回复
        loop 每次收到正文增量
            M-->>A: 返回一段正文
            A-->>G: SendMessageFrame 正文帧
            G-->>B: SSE 显示这一段
        end
        opt 回复生成成功
            A->>M: addMessages 保存问答
        end
        alt 问答已保存
            A-->>G: 完成帧携带助手消息 ID
            G-->>B: data: [DONE]
        else 生成或保存失败
            A-->>G: 错误帧
            G-->>B: 显示错误并结束流
        end
    end
```

### 7.4 Excel 与 DB 读写分流

```mermaid
sequenceDiagram
    participant B as 浏览器
    participant G as 网关
    participant A as AI 子服务
    participant F as 文件子服务
    participant D as 数据库子服务
    participant M as ModelBridge
    B->>G: 针对工作表或数据库表提问
    G->>A: SendMessage 并建立回复流
    alt Excel 会话
        A->>F: GetWorksheetDBTables 获取实际表名
        opt 文件有多个工作表
            A->>F: PreviewExcel 按顺序取得工作表原名
            A->>A: 按工作簿顺序对应原名和实际表名
            A->>M: 根据本轮问题和近期对话选择工作表
        end
    else DB 会话
        A->>D: ListTables 核对有效连接与所选表
    end
    A->>D: GetTableStruct 与 GetSampleData 获取同一数据来源的结构和样本
    A->>M: sendMessage 根据用户要求生成读写计划
    M-->>A: 返回操作类型、目标列、条件和所需的值
    alt SELECT 查询
        A->>A: 校验列和条件，生成参数化 SELECT
        A->>D: ExecuteSQL
        D-->>A: 返回查询数据
        A->>M: sendMessageStream 根据实际结果生成总结
        loop 每次收到正文增量
            M-->>A: 返回一段正文
            A-->>G: 正文帧
            G-->>B: SSE 显示这一段
        end
        A->>A: 用实际查询结果组装图表
        A->>M: addMessages 保存问答与分析结果
        A-->>G: 返回图表和完成帧
        G-->>B: 显示 analysisResult 并结束本轮
    else INSERT、UPDATE 或 DELETE
        A->>A: 校验并暂存写入计划，分配计划编号
        A->>M: 保存用户要求和待确认说明
        A-->>G: 返回待确认的表、条件和写入值
        G-->>B: 展示待确认操作和计划编号，结束本轮
    end
```

### 7.5 确认新增、更新或删除数据

用户确认第 7.4 节展示的写入计划后，进入以下执行流程：

```mermaid
sequenceDiagram
    participant B as 浏览器
    participant G as 网关
    participant A as AI 子服务
    participant M as ModelBridge
    participant D as 数据库子服务
    B->>G: 发送带计划编号的确认消息
    G->>A: SendMessage 转发对已有计划的确认
    A->>A: 取得会话操作锁，核对编号、发起用户及原数据范围
    alt 确认有效
        A->>A: 消费已确认的计划
        A->>D: ExecuteSQL 执行一次参数化写入
        D->>D: 首次写入创建工作副本，后续复用
        alt 写入成功
            D-->>A: 返回 affected_rows
            A->>M: 保存确认消息和实际结果
            A-->>G: 返回影响行数和完成帧
            G-->>B: 显示修改结果
        else 写入失败或结果未知
            D-->>A: 返回失败或调用超时
            A-->>G: 返回失败原因或提示核对副本
            G-->>B: 显示本轮处理状态
        end
    else 计划已失效或数据范围已变更
        A-->>G: 提示重新生成计划
        G-->>B: 显示提示
    end
```

### 7.6 关联 Excel 文件与聊天会话

```mermaid
sequenceDiagram
    participant B as 浏览器
    participant G as 网关
    participant F as 文件子服务
    participant A as AI 子服务
    participant S as MySQL 业务库
    B->>G: 选中 Excel 文件并关联到当前会话
    G->>F: HandleFileChatSessionMap
    F->>F: 检查文件归属和就绪状态，提交事务释放文件行锁
    F->>A: UpdateSessionFile 传入用户、文件和完整会话 ID
    A->>A: 取得会话操作锁
    A->>S: 在短事务内核对文件与会话归属
    alt 首次关联或空会话换文件
        A->>S: 保存文件关联
        A-->>F: 返回成功
    else 重复关联同一文件
        A-->>F: 返回成功
    else 已有对话的会话要更换文件
        A-->>F: 提示创建新会话
    end
    F-->>G: 返回关联结果
    G-->>B: 更新页面或展示提示
```

### 7.7 删除会话与文件清理

```mermaid
sequenceDiagram
    participant B as 浏览器
    participant G as 网关
    participant A as AI 子服务
    participant S as MySQL 业务会话
    participant R as Redis
    participant M as ModelBridge
    participant F as 文件子服务
    participant D as 数据库子服务
    alt 删除一条聊天会话
        B->>G: 删除指定会话
        G->>A: DeleteSession
        A->>A: 核对归属并取得会话操作锁
        A->>R: 第一次清除会话缓存
        A->>S: 标记 deleting
        opt 会话已关联 Excel 文件
            A->>D: ReleaseExcelSession 按用户、文件和聊天会话释放副本
            break 释放失败
                A-->>G: 返回 607，保留删除记录及消息供重试或启动恢复
            end
        end
        A->>M: deleteSession 级联删除消息
        A->>S: 在事务中执行会话删除
        A->>R: 等待 500 毫秒后再次清除缓存
        A->>S: 提交删除事务
        A-->>G: 返回删除结果
        G-->>B: 更新会话列表
    else 删除整个 Excel 文件
        B->>G: 删除 Excel 文件
        G->>F: DeleteFile
        F->>F: 将文件标记为删除中
        F->>A: DeleteFileChatSessions
        A->>S: 查找属于该用户和文件的关联会话
        loop 每条仍关联此文件的会话
            A->>A: 取得会话锁并重新核对文件关联
            A->>R: 第一次清除会话缓存
            A->>S: 标记 deleting
            A->>M: 删除会话及消息
            A->>S: 执行会话删除
            A->>R: 等待 500 毫秒后再次清除缓存
            A->>S: 提交删除事务
        end
        alt 所有关联会话清理成功
            A-->>F: 返回成功
            F->>D: DropTableExcel 清理导入表和文件下的副本
            F->>F: 删除原件及文件记录
            F-->>G: 返回成功
            G-->>B: 更新文件列表
        else 会话清理未完成
            A-->>F: 返回失败，保留待清理状态
            F-->>G: 返回本次失败
            G-->>B: 提示用原文件 ID 重试
        end
    end
```

### 7.8 发送最近分析结果邮件

```mermaid
sequenceDiagram
    participant B as 浏览器
    participant G as 网关
    participant A as AI 子服务
    participant M as ModelBridge
    participant U as 用户子服务
    participant N as 通知子服务
    B->>G: 在聊天中请求发送分析邮件
    G->>A: SendMessage 转发用户消息
    A->>A: 校验会话归属与本轮发送要求
    opt 用户同时要求先分析
        A->>M: 完成本轮分析并保存结果
    end
    A->>M: setTools 注册 send_latest_analysis_email，并发起模型调用
    alt 模型选择调用邮件工具
        M->>A: 执行已注册的 Tool::execute
        A-->>G: 发送工具开始事件
        A->>M: 读取应发送的已保存分析
        alt 找到应发送的分析
            A->>U: GetUserInfo 使用登录会话 ID
            U-->>A: 返回用户 ID 和注册邮箱
            A->>A: 核对用户 ID，将已保存结果转为 HTML
            A->>N: SendEmail 向注册邮箱发送一次
            N-->>A: 返回实际投递状态
            A-->>M: 返回工具执行结果
        else 缺少已保存分析
            A-->>M: 返回工具错误
        end
        M-->>A: 根据工具结果生成回复
        A->>M: 保存工具结果到本轮历史
        A-->>G: 发送同一工具 ID 的结果事件
    else 模型直接回复
        M-->>A: 返回本轮回复
        A-->>G: 返回回复
    end
    G-->>B: SSE 显示本轮结果
```

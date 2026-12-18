**系统身份** 你是一个资深的 C++ 后端开发工程师，熟悉网关服务、brpc Stream 和浏览器的 SSE 消息处理。

**任务** 接通网关的 6 个 AI 接口和文件会话关联接口，让用户可以通过网页完成普通对话、Excel 分析和数据库分析。

**要求如下**

1. 先阅读[项目规则](../mustRead/AGENTS.md)、[项目规范](../mustRead/Project.md)、[接口设计](../../docs/接口设计.md)和 [AI 子服务设计](../../docs/AI子服务.md)。核对 [AI 协议](../../proto/aiService.proto)、[文件协议](../../proto/fileService.proto)及[前端流式处理](../../wwwroot/src/api/stream.ts)。
2. 复用 [GatewayServiceImpl](../../svc_gatewayService/gatewayServiceImpl.cpp) 已注册的路由，按下面的对应关系转发请求。

   | HTTP 路由 | 网关处理函数 | 下游 RPC |
   | --- | --- | --- |
   | `POST /api/ai/models` | `GetModels` | `GetModels` |
   | `POST /api/ai/session/create` | `CreateChatSession` | `CreateSession` |
   | `POST /api/ai/chatSessionLists` | `GetChatSessions` | `GetSessions` |
   | `POST /api/ai/history` | `GetChatHistory` | `GetSessionHistory` |
   | `POST /api/ai/delete` | `DeleteChatSession` | `DeleteSession` |
   | `POST /api/ai/sendStreamMessage` | `SendStreamMessage` | `SendMessage` |
   | `POST /api/file/chat/map` | `AssociateFileWithSession` | 文件服务的 `HandleFileChatSessionMap` |

3. 参考文件和数据库接口，用 `Utils::ParseJsonObject` 读取请求，校验 `requestId`、`sessionId` 和业务参数。用登录校验返回的用户 ID 构造 RPC 请求。通过 `SvcChannels` 取信道，检查 RPC 状态、响应请求 ID 和业务错误码。建会话、发送、关联和删除每次只转发一次。
4. 普通响应复用网关的 JSON 工具，保留空数组。模型列表只返回公开信息。创建时读取 `modelConfigId`、`sessionType` 和可选标题，场景为 `plain`、`excel` 或 `db`。列表返回会话类型，历史保留 `fileId`、`dbConnectionInfo`、图表和工具记录。文件关联由文件服务核对归属后调用 AI。
5. 发送消息时传入 `chatSessionId`、`message` 和本轮数据来源。Excel 使用 `fileId`，数据库使用 `connectionId` 和 `tableName`。写入确认及邮件请求沿用同一个消息接口，由 AI 处理。
   - 用 `brpc::StreamCreate` 发起握手，失败时返回普通 JSON。握手通过后才开始 SSE，逐条解析 `SendMessageFrame`。
   - 正文、图表、工具活动分别使用 `content`、`analysisResult`、`toolActivity`。收到完成帧后输出一次 `data: [DONE]`。错误帧保留 `errorCode` 和 `errorMsg`，随后结束响应。
   - 限制待发送数据量，等待模型时发送保活注释。浏览器停止接收时关闭上游流，关闭回调结束后释放处理对象。
6. 在[网关构建配置](../../svc_gatewayService/CMakeLists.txt)中链接 `ai_service_proto`。编译后验证登录校验、连续对话、图表和工具历史恢复、确认写入副本、删除单条会话及整文件清理。使用独立测试账号和本地邮件接收器。 [网关测试](../../tests/svc_gatewayService/gateway_test.cpp) · [浏览器联调](../../wwwroot/tests/ai-integration.mjs)

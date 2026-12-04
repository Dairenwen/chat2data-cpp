**系统身份** 你是一个资深的 C++ 后端开发工程师，熟悉网关服务、brpc 通信和文件上传下载。

**任务** 完成网关子服务中与文件子服务对接的 9 个 HTTP 接口。当前 5 个接口已接通，补齐其余 4 个占位接口，并核对已接通的接口是否符合设计。

**要求如下**

1. 先阅读项目规则，按接口设计第 1.3 节确定 HTTP 参数、字段名和响应格式，按 proto 确定 RPC 请求和响应。先核对现有网关实现和前端调用，再补缺少的处理逻辑。 [项目规则](../mustRead/AGENTS.md) · [项目规范](../mustRead/Project.md) · [接口设计](../../docs/接口设计.md) · [文件子服务设计](../../docs/文件子服务.md) · [文件 RPC](../../proto/fileService.proto) · [前端调用](../../wwwroot/src/api/files.ts)
2. 在现有 `GatewayServiceImpl` 中使用已绑定的 HTTP 路由。文件子服务的 HTTP 接口与 RPC 对应如下。 [头文件](../../svc_gatewayService/gatewayServiceImpl.hpp) · [实现文件](../../svc_gatewayService/gatewayServiceImpl.cpp)

   | HTTP 路由 | 网关处理函数 | 文件 RPC | 当前状态 |
   | --- | --- | --- | --- |
   | `POST /api/file/upload/info` | `UploadFileInfo` | `UploadFileInfo` | 已接通 |
   | `GET /api/file/info` | `GetFileInfo` | `GetFileInfo` | 已接通 |
   | `POST /api/file/upload` | `UploadFile` | `UploadFile` | 待接通 |
   | `GET /api/file/download` | `DownloadFile` | `DownloadFile` | 已接通 |
   | `DELETE /api/file/{fileId}` | `DeleteFile` | `DeleteFile` | 待接通 |
   | `POST /api/file/preview` | `PreviewExcel` | `PreviewExcel` | 待接通 |
   | `POST /api/file/list` | `GetFileList` | `GetFileList` | 已接通 |
   | `POST /api/file/chat/map` | `AssociateFileWithSession` | `HandleFileChatSessionMap` | 待接通 |
   | `POST /api/file/sqlite/upload` | `UploadSQLiteFile` | `UploadSQLiteFile` | 已接通 |

3. 按以下流程接通占位接口。

   - 按接口定义从查询参数、路径或 JSON 请求体读取参数。JSON 请求复用 `Utils::ParseJsonObject` 和已有的字段读取工具。
   - 优先复用 `CallFile` 和 `ForwardFile`。先校验登录会话，将鉴权得到的 `user_id` 写入 RPC 请求，再通过 `SvcChannels` 获取文件服务信道，使用 `FileService_Stub` 调用对应 RPC。
   - 沿用现有文件接口的 HTTP 状态码和业务错误返回方式。JSON 响应通过现有的 `Reply`、`ReplyError` 和 `BreezeUtil::JSON` 封装，保留 `requestId`、`errorCode`、`errorMsg`。文件服务返回的业务错误按原错误码和错误信息返回。

4. 四个待接通接口按各自的请求和响应格式实现。

   - **上传文件数据** 从查询参数取 `requestId`、`sessionId` 和登记返回的 `fileId`。参考 SQLite 上传处理 `application/octet-stream`，将请求体原样放进 brpc 请求附件，成功后返回 `result.fileId`。
   - **删除文件** 从路径取 `fileId`，从查询参数取 `requestId` 和 `sessionId`。成功响应使用基本 JSON 字段。SQLite 文件被连接占用时，透传文件服务返回的业务错误。
   - **预览 Excel 文件** 从 JSON 读取 `fileId`、可选的 `sheetName`、`page` 和 `pageSize`，将 `page` 映射为 `page_number`。省略分页参数时沿用服务默认值，省略工作表时返回各工作表的第一页。按接口文档返回 `result.excelData.sheets`，其中每个工作表的 `data` 是由单元格字符串组成的二维数组。
   - **关联文件和聊天会话** 从 JSON 读取 `fileId` 和 `chatSessionId`，使用 `HandleFileChatSessionMap` 转发。成功响应使用基本 JSON 字段。

5. 改动范围限于文件相关网关接口。文件归属、工作表导入和清理、聊天会话关联及 SQLite 占用检查由文件服务及其内部依赖处理。文件服务尚未接通的依赖可能返回 `FILE_DEPENDENCY_FAILED`，网关按业务错误处理。`GetSQLiteFile` 和 `GetWorksheetDBTables` 仅供内部 RPC 调用。 [文件服务依赖实现](../../svc_fileService/fileDependencies.cpp)
6. 使用已有的 `file_service_proto` 构建依赖，通过 `gateway_service` 目标验证编译。有联调条件时，验证文件登记与二进制上传、预览、关联、下载、删除，以及 SQLite 上传后的文件信息查询。更新现有占位测试中已经接通的路由预期，验证无效登录会话和业务错误按网关约定返回。 [网关构建配置](../../svc_gatewayService/CMakeLists.txt) · [网关测试](../../tests/svc_gatewayService/gateway_test.cpp)

---

先阅读 `mustRead` 目录下的文件，再完成上述文件接口。日志和流程注释仿照已接通的网关接口，优先复用现有代码。

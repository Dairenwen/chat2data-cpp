# chat2Data 前端

React 19 + TypeScript + Vite + Tailwind CSS 4。前端只负责界面与 HTTP 通信，复用现有 C++ Gateway，不使用 Mock。

## 开发

```bash
cd chat2data/wwwroot
npm install
GATEWAY_URL=http://127.0.0.1:9000 npm run dev
```

`GATEWAY_URL` 为网关地址，默认 `http://127.0.0.1:9000`。Vite dev server 将 `/api` 和 `/health` 转发到该地址。

## 构建

```bash
npm run build
```

先执行 `tsc --noEmit`，再输出到 `dist/`。网关挂载 `wwwroot/dist`，`base` 为相对路径。

网关没有 SPA 回退，前端使用 Hash 路由（如 `/#/excel`），刷新和直接访问均可加载。

## 目录

| 目录 | 内容 |
| --- | --- |
| `src/api` | 请求封装（`client.ts`）、SSE（`stream.ts`）、用户 / 文件 / 数据库 / AI 接口 |
| `src/store` | zustand：登录会话、主题、Toast、数据库连接 |
| `src/hooks` | 聊天流式、Excel 上传、模型列表 |
| `src/components` | 通用组件与工作台组件 |
| `src/pages` | 智能 Excel、智能 DB、我的文件、历史会话、个人中心 |

## 联调说明

- `sessionId` 保存在 `localStorage`，数据库密码只在内存中使用。
- 支持 `plain`、`excel`、`db` 三种会话。正文、图表和工具进度通过 SSE 到达，刷新后通过历史接口恢复。写入前请核对计划并发送带编号的确认消息。

## 当前接通范围

用户接口沿用现有流程。Excel 支持登记、上传、分页预览、选择已有文件和下载，文件操作独立于聊天会话。SQLite 支持上传、连接、预览和断连后删除。MySQL 支持连接、列出表、读取数据、查询修改状态和断连。原表和备份表都可分页、跳页并显示总行数。默认每页 50 行，可调整为 1 至 100 行。

从“我的文件”打开 SQLite 后点击连接。已有连接时先显示连接卡片，断开后可连接选中的文件，保持每次连接都有对应的断开入口。

Excel 文件关联会话后可以提问。删除文件会一起清理对应会话，清理中断时可以在原浏览器继续删除。SQLite 占用错误由网关返回并在页面展示。

## 浏览器流程回归

`tests/frontend-flows.mjs` 使用 Playwright 驱动真实页面，并按现有网关契约模拟 HTTP 响应。覆盖 Excel 上传与分页、MySQL 和 SQLite 连接与断连、文件占用提示、原表切换、移动端入口、登录及会话失效。真实数据库和文件解析需在业务服务启动后另行联调。

先构建并启动前端静态服务，然后在已有 Playwright 的环境执行。第二、三个参数可指定现有 Playwright 模块和 Chromium 路径。

```bash
npm run build
node tests/frontend-flows.mjs http://127.0.0.1:4173
```

### 真实 AI 联调

使用 Node.js 22.13 及以上版本和独立测试账号，在当前终端为 `CHAT2DATA_TEST_SESSION` 设置测试登录会话 ID。启动各服务并配置可用模型后，执行以下命令，参数与上面的浏览器回归一致。

```bash
node tests/ai-integration.mjs http://127.0.0.1:9000
```

用例直接访问网关，检查多轮回复、Excel 多工作表、SQLite 读写、图表和历史恢复。运行结束后清理本次创建的文件、会话和连接。仅在通知服务连接本地 SMTP 测试收件器的环境，可额外设置 `CHAT2DATA_TEST_LOCAL_SMTP=1` 验证邮件调用和历史展示。

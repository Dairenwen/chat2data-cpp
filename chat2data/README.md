# Chat2Data 开发指南

部署请从[仓库首页](../README.md)和[单机部署指南](../deploy/README.md)开始。本页说明如何在已有 C++ 开发环境中修改和测试源码。

## 代码结构

| 目录                                             | 作用                                         |
| ------------------------------------------------ | -------------------------------------------- |
| `common/`、`proto/`                          | 公共错误、工具与服务间 Protobuf 协议         |
| `data/`                                        | ODB 实体和 MySQL 建表脚本                    |
| `svc_gatewayService/`                          | 静态资源、HTTP 接口、流式响应与服务发现      |
| `svc_userService/`、`svc_notifyService/`     | 用户、登录会话与邮件通知                     |
| `svc_fileService/`、`svc_excelParseService/` | 文件存取、工作簿解析和预览                   |
| `svc_dbService/`、`svc_aiService/`           | 数据库访问、工作副本、模型调用与执行计划     |
| `wwwroot/`                                     | React、TypeScript、Vite 前端和浏览器回归脚本 |
| `tests/`、`docs/`                            | 服务测试、测试样例和设计文档                 |

## 编译后端

以下命令从仓库根目录执行。先准备提供 GCC、CMake、ODB、brpc、Protobuf、GTest 和各中间件客户端的开发环境。开发镜像见 [Dockerfile](../Dockerfile)，此前使用的独立开发环境见[历史说明](docs/历史开发环境.md)。

```bash
./scripts/prepare.sh
python3 scripts/configure.py --local
# 编译前先按下文填写服务配置和测试库凭据。
cmake -S chat2data -B chat2data/build \
  -DBREEZEKIT_SOURCE_DIR="$PWD/.docker-input/libSource/cpp-service-kit" \
  -DMODELBRIDGE_SOURCE_DIR="$PWD/.docker-input/libSource/ModelBridge" \
  -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build chat2data/build -j 2
ctest --test-dir chat2data/build --output-on-failure
```

集成测试依赖可用的测试 MySQL、Redis、etcd 和 FastDFS。请使用独立测试环境，避免在生产库上运行。若已按原开发环境在仓库同级的 `libSource` 下准备好三个依赖，可省略准备步骤与两项路径参数。

### 本地启动和测试配置

在仓库根目录运行一次 `python3 scripts/configure.py --local`。在 `config/local/` 中分别填写 user、file、ai 的 MySQL 和 Redis 凭据，db 的 MySQL 凭据，以及 notify 的 SMTP 账号和授权码。模型配置使用 `chat2data/ai-models.json`，可复制 `chat2data/svc_aiService/ai-models.example.json` 后只保留有效模型。模板中的相对路径按默认 `chat2data/build/svc_*` 工作目录解析，使用自定义构建目录时请同步修改 ai 和 notify 的资源路径。

`test-user.flags`、`test-db.flags` 只用于集成测试。填入隔离的测试环境账号，确保能创建和删除临时测试库。禁止使用生产库。测试启动的用户服务子进程读取相同的测试配置，并使用测试临时端口和库名。服务配置和测试配置均不提交。

```bash
python3 scripts/configure.py --local --check
./chat2data/start_services.sh
# 另开终端停止
./chat2data/stop_services.sh
```

启动脚本为每个业务进程传入对应的 `--flagfile`。开发环境的 AI 和数据库状态默认保存在各自工作目录中，清空构建目录前请先停机并备份。Compose 的文件布局及升级方式见[部署指南](../deploy/README.md)。

## 编译前端

使用 Node.js 22.12 或更新的兼容版本，在仓库根目录执行以下命令。

```bash
cd chat2data/wwwroot
npm ci
npm run check
npm run build
```

`npm run dev` 启动开发服务器，API 默认代理到 `http://127.0.0.1:9000`。使用其他网关端口时设置 `GATEWAY_URL`。发布前请同步提交 `dist/` 下的新增、更新和删除，确保入口 HTML 引用的资源都存在。

已安装 Playwright 和 Chromium 后，可用 `node tests/frontend-flows.mjs http://127.0.0.1:9000` 检查界面交互。该脚本模拟 API，真实服务链路需另按[验收步骤](../deploy/README.md#验收与排障)检查。

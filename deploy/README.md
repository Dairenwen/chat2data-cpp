# Chat2Data 单机部署

Compose 启动 7 个业务容器和 5 个依赖容器。所有命令从仓库根目录或发布包解压目录运行。新部署使用独立数据卷，不会导入开发环境数据。

## 环境与安装方式

需要 Linux x86-64、Docker Engine、Compose v2 和 Python 3.9+。源码构建还需要 Buildx、Bash、Git、tar；发布包安装不需要源码构建工具。端口 `9000` 需空闲，并为 FastDFS 预留足够磁盘空间。ARM64 需具备 amd64 模拟能力；不要将业务镜像改成 arm64。

**安装发布包**：获取同一版本的压缩包和 `SHA256SUMS`，执行：

```bash
sha256sum -c SHA256SUMS
tar -xzf chat2data-0.1.0-linux-amd64.tar.gz
cd chat2data-0.1.0-linux-amd64
docker load -i chat2data-image.tar
```

然后进行“配置”和“启动”步骤。

**从源码构建**：`prepare.sh` 从 `../libSource` 导出锁定版本的 BreezeKit、ModelBridge 和 OpenXLSX；缺少对应提交时会通过 HTTPS 获取。也可指定源码目录：

```bash
./scripts/prepare.sh
docker compose build gateway
```

一次构建会生成全部 7 个业务程序。内存紧张时使用 `docker compose build --build-arg JOBS=1 gateway`。构建需要开发镜像和 FastDFS 镜像；镜像站不可用时可替换开发镜像（`SDK_IMAGE` build arg）和 `compose.yaml` 中的 FastDFS 镜像。发布包已含业务镜像，无需执行此步骤。

`gateway` 是唯一配置构建的服务；七个业务容器共用构建出的镜像、用不同命令启动。最终镜像不包含编译器和源码。

## 配置

首次部署生成私有配置：

```bash
python3 scripts/configure.py
```

脚本创建 `config/docker/`，生成服务 flags、MySQL/Redis 凭据及 AI 模型配置；重复运行不会覆盖现有配置。不要把模板直接挂载，也不要公开配置目录或凭据。
配置目录权限必须为 `0700`；检查不通过时运行 `chmod 700 config/docker`。

首次使用需编辑：

- `config/docker/notify.flags`：填写 `--smtp_username`、`--smtp_password`；可按需调整 SMTP 地址和发件人。
- `config/docker/ai-models.json`：默认是 Ollama `qwen2.5:7b`。确认模型可用，或配置云端模型的 `baseUrl`、`apiKey` 和模型名；删除未使用的示例并保留稳定的 `configId`。

每个 flags 参数单独一行，格式为 `--参数名=值`，不要加引号或重复键。Compose 将每个服务自己的 flags 挂载为容器内 `/app/service.flags`；**不使用 `.env`、`export` 或 `--fromenv`**。

| 配置文件           | 用途                                 |
| ------------------ | ------------------------------------ |
| `gateway.flags`  | HTTP 端口、etcd 和下游服务           |
| `user.flags`     | MySQL、Redis、通知服务               |
| `notify.flags`   | SMTP 和验证码邮件                    |
| `excel.flags`    | Excel 服务和 FastDFS Tracker         |
| `file.flags`     | 文件元数据、缓存和存储               |
| `db.flags`       | 数据库、SQLite 和查询限制            |
| `ai.flags`       | 模型文件、状态目录、数据库和服务发现 |
| `ai-models.json` | 模型端点、密钥、协议和 `configId`  |

MySQL 初始化凭据在 `mysql-*` 文件中，健康检查使用 `mysql-client.cnf`；Redis 密码在 `redis.conf` 中。业务服务的连接凭据也写在相应 flags 文件里。配置检查会校验键名、凭据一致性、文件权限和模型：

```bash
python3 scripts/configure.py --check
docker compose config -q
```

本地开发使用另一套配置：`python3 scripts/configure.py --local` 生成 `config/local/`，再用 `python3 scripts/configure.py --local --check` 检查，并运行 `./chat2data/start_services.sh`。不要将本地配置与 Compose 配置混用；集成测试的 `test-user.flags`、`test-db.flags` 应使用隔离测试账号和数据库。

## 启动与验收

源码构建完成或业务镜像已导入、配置已检查后执行：

```bash
docker compose up -d --no-build --wait
docker compose ps
curl -fsS http://127.0.0.1:9000/health
docker compose logs --tail=60 gateway ai db
```

应有 12 个健康容器。访问 `http://127.0.0.1:9000`，测试注册登录、上传并预览多工作表 `.xlsx`、查询和确认修改；另测试真实模型请求及邮件验证码。后两项需要有效的模型和 SMTP 配置。

| 服务                              |         容器端口 | 数据                                      |
| --------------------------------- | ---------------: | ----------------------------------------- |
| gateway                           |             9000 | 唯一映射到宿主机，默认 `127.0.0.1:9000` |
| user、notify、excel、file、db、ai |       9001–9006 | `db`、`ai` 使用同名卷                 |
| MySQL、Redis、etcd                | 3306、6379、2379 | `mysql`、`redis`、`etcd` 卷         |
| FastDFS tracker、storage          |     22122、23000 | `tracker`、`storage` 卷               |

服务通过 Compose 服务名互联并注册到 etcd。健康检查只确认进程或中间件可用，不验证外部模型和邮件授权。MySQL 仅在空数据卷首次启动时执行 `chat2data/data/sql/` 建表；已有卷不会重跑脚本或应用新密码，schema 变更需手动迁移。

远程访问建议使用 SSH 隧道：`ssh -L 19000:127.0.0.1:9000 user@server`，然后访问 `http://127.0.0.1:19000`。公网部署需在网关前配置 TLS、访问控制、限速和流式转发，并限制 DB 出站网络；代理日志不要记录含 `sessionId` 的 URL 查询串。

## 迁移、更新与备份

- **从旧版迁移**：先备份配置、镜像和数据卷，并保持 Compose 项目名及卷名不变。将旧 MySQL 管理密码同步到 `mysql-root`，业务密码同步到 `mysql-password`、`mysql-client.cnf` 及 user/file/ai/db flags；将 Redis 密码同步到 `redis.conf` 和 user/file/ai flags。新生成的凭据不会自动修改已有数据库账号。轮换密码需先在对应服务端修改，再更新配置。
- **更新代码**：重新运行 `./scripts/prepare.sh`、`docker compose build gateway`，再执行 `docker compose up -d --no-build --wait`。修改配置文件后使用 `docker compose up -d --no-build --force-recreate 服务名` 使其重新挂载。
- **停止与恢复**：使用 `docker compose stop`、`docker compose start`。不要对有数据的部署运行 `docker compose down -v`。
- **备份**：暂停写入并停止服务，对全部 7 个命名卷做一致性快照；配置另行加密备份。仅备份 MySQL 无法恢复 FastDFS 原文件。恢复应先在隔离项目中演练。
- 重启 `db` 会中断连接并丢弃临时工作副本；重启 `ai` 会使待确认计划失效。模型文件变更后可用 `docker compose up -d --no-build --force-recreate ai`。

## 常见排查与发布

| 问题                | 检查                                                                                                   |
| ------------------- | ------------------------------------------------------------------------------------------------------ |
| 网关无法连接下游    | `docker compose exec dev-etcd etcdctl get / --prefix --keys-only`，确认 6 个 RPC 服务已注册          |
| AI 启动或请求失败   | 检查 `config/docker/ai-models.json`、权限、模型 ID 和协议；查看 `docker compose logs --tail=50 ai` |
| 上传失败            | 查看 `docker compose logs dev-tracker dev-storage file` 和磁盘空间；FastDFS 默认会预留 20% 空间      |
| 外部 MySQL 连接失败 | 检查 db 容器网络连通性和数据库授权；容器内 `127.0.0.1` 指向容器自身                                  |
| 未收到验证码        | 检查 SMTP 地址、账号、授权码、出站端口和 notify 日志                                                   |

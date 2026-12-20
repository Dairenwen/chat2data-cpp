# Chat2Data v0.1.0

本版面向 Linux x86-64 单机自部署，包含普通对话、智能 Excel 助手和智能 DB 助手。模型由部署者配置，数据源可选 Excel 工作簿、SQLite 文件或 MySQL 实例。

## 功能

- 多轮流式对话、模型切换、会话历史、Markdown 表格与 Mermaid 图。
- Excel 多工作表预览、SQLite 和 MySQL 表预览、自然语言单表统计与图表分析。
- 写入前核对计划，确认后在工作副本上执行。支持对照原表和备份表、跳页与每页行数调整。
- 七个业务服务通过 gflags 文件配置，Compose 管理服务发现、数据库、缓存和文件存储。

## 安装

下载同一版本的 `chat2data-0.1.0-linux-amd64.tar.gz` 和 `SHA256SUMS`，在同一目录执行以下命令。需要 Docker Compose v2、Python 3 和可拉取中间件镜像的网络。

```bash
sha256sum -c SHA256SUMS
tar -xzf chat2data-0.1.0-linux-amd64.tar.gz
cd chat2data-0.1.0-linux-amd64
docker load -i chat2data-image.tar
python3 scripts/configure.py
```

填写 `config/docker/notify.flags` 中的 SMTP 账号和授权码，在 `config/docker/ai-models.json` 中确认模型地址和名称。再执行以下命令。

```bash
python3 scripts/configure.py --check
docker compose up -d --no-build --wait
docker compose ps
```

打开 [本机网关](http://127.0.0.1:9000)。部署包内的 `deploy/README.md` 说明了配置、备份和升级方式。

## 升级与限制

- 单个上传文件最大 10 MiB。当前支持 `.xlsx` 和 `.db`。数据库查询计划只操作当前表，多表关联请先在数据源侧整理。
- 数据库工作副本随连接释放。切换数据源会开启新会话，临时改动不会带入新连接。
- 不附带模型权重、API 密钥或邮件服务。使用远程模型前请确认数据授权。默认仅在本机监听，公开访问前请配置 TLS 和访问控制。

许可证为 GPL-3.0，详见 `LICENSE`。

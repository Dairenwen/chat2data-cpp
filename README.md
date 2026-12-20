<p align="center">
  <img src="chat2data/docs/screenshots/logo.svg" width="92" height="92" alt="Chat2Data">
</p>
<h1 align="center">Chat2Data</h1>
<p align="center">用自然语言探索 Excel、SQLite 和 MySQL，在工作副本上验证修改。</p>
<p align="center">
  <a href="chat2data/CMakeLists.txt"><img alt="C++17" src="https://img.shields.io/badge/C%2B%2B-17-175e98"></a>
  <a href="chat2data/wwwroot/package.json"><img alt="React + TypeScript" src="https://img.shields.io/badge/React-TypeScript-3178c6"></a>
  <a href="deploy/README.md"><img alt="Docker Compose" src="https://img.shields.io/badge/Docker-Compose-16765e"></a>
  <a href="LICENSE"><img alt="GPL v3" src="https://img.shields.io/badge/license-GPLv3-53565a"></a>
</p>
<p align="center">
  <a href="#功能一览">功能一览</a> · <a href="#快速开始">快速开始</a> · <a href="RELEASE.md">版本说明</a> · <a href="deploy/README.md">部署指南</a> ·
  <a href="chat2data/docs/项目设计.md">架构设计</a> · <a href="chat2data/docs/接口设计.md">接口文档</a> ·
  <a href="https://github.com/Dairenwen/chat2data-cpp/issues">反馈问题</a>
</p>

## 介绍

Chat2Data 是一款可自行部署的中文数据分析助手。把工作簿放在对话旁边，先核对数据，再用自然语言提问。模型负责理解问题、生成结构化计划和解释结果，数据库服务负责校验、查询和写入工作副本。

例如，上传一份包含「地区、商品、数量、单价」的销售明细后，可以连续提问：

1. “检查这份表有哪些列，哪些单价为空？”
2. “按地区统计销售额。销售额按数量乘单价计算，按金额降序画柱状图。”
3. “只把华东地区的单价上调 5%，保留两位小数。先给我看修改计划。”
4. 核对条件和计算方式后点击确认，再问“按同一口径重新统计，告诉我变化最大的地区”。

这组问题需要真实列名和可计算的数据。多级表头、合并单元格或自由文本可能需要补充说明。

## 功能一览

| 工作区          | 能做什么                                                                              |
| --------------- | ------------------------------------------------------------------------------------- |
| 普通对话        | 多轮问答、流式输出、同一会话切换模型。支持复制、评价、重新发送和失败重试              |
| 智能 Excel 助手 | 上传或复用工作簿，切换工作表、分页预览、核对列名，用自然语言统计、筛选和计算          |
| 智能 DB 助手    | 连接 MySQL 或上传 SQLite 数据库，选择表，查看原表与备份表、总行数、分页结果和修改状态 |
| 结果分析        | 查看各轮分析记录，同一轮可显示多张图，按指标切换表格、柱状图和饼图                    |
| 我的文件        | 按文件名搜索、按类型筛选、查看详情、预览、下载原件和删除文件                          |
| 历史会话        | 找回对话、模型和分析结果，管理最近会话、置顶、上移、下移和删除                        |
| 个人中心        | 昵称首字头像、邮箱、在线状态、文件管理、提问活动热力图、主题和字体设置                |

### 对话、编辑与阅读

- 输入框原位渲染 Markdown，支持列表、公式、表格和图表。可将带表头的规则单元格区域从电子表格粘贴为表格。
- 回答支持标题、引用、任务列表、行内代码、语法高亮、数学公式和 Mermaid 图。表格可复制、放大，Mermaid 可复制源码或下载 SVG。
- 对话支持定位历史问题、返回底部、拖动分栏、折叠侧栏和展开预览。可选择浅色、深色或跟随系统，调整字体和字号。
- 可用密码或邮箱验证码登录。配置 SMTP 后，能请求把最近一次分析结果发送到当前账号邮箱。
- 提问活动支持按年切换每日、每周与累计视图，展示累计提问、单日峰值、活跃天数和连续天数。

### 数据源与工作副本

| 数据源 | 接入方式                                     | 使用边界                                                                        |
| ------ | -------------------------------------------- | ------------------------------------------------------------------------------- |
| Excel  | 上传 `.xlsx`，支持多工作表                 | 单文件不超过 10 MiB。预览显示原工作表，分析修改作用于会话工作副本               |
| SQLite | 上传或选择已有 `.db` 文件                  | 单文件不超过 10 MiB。连接占用时先断开再删除                                     |
| MySQL  | 提供主机、端口、数据库、用户名、密码和字符集 | DB 容器必须能够访问目标库。查询需要读取权限，写入工作副本还需要创建临时表的权限 |

- **先看计划再修改**。读取可以直接执行。新增、更新、删除需要用户确认。写入只影响工作副本，下载原件不会包含这些临时改动。
- **会话和数据源对应**。前端在更换文件或数据库时新建会话。同一数据库内可以切换表，同一工作簿内可以切换工作表。
- **重连有边界**。原浏览器有可用连接信息时最多自动尝试三次。MySQL 密码不持久化，需要密码时重新输入。数据库连接断开或空闲回收后，原临时副本不会随历史对话恢复。
- **结果可以核对**。数据库预览默认每页 50 行，可调整为 1 至 100 行并直接跳页。分析查询默认最多返回 1,000 行，单次写入默认最多影响 10,000 行，实际还受执行时限和响应大小限制。

### 查询与图表

| 能力     | 支持范围                                                                                                     |
| -------- | ------------------------------------------------------------------------------------------------------------ |
| 查询     | 当前单表的列选择、条件过滤、分组、排序以及 COUNT、SUM、AVG、MIN、MAX                                         |
| 过滤     | 比较、LIKE、IN、BETWEEN、空值判断，多个条件按 AND 组合                                                       |
| 写入     | 单行或批量新增、带条件的更新和删除。支持将试算结果与原值一起查询                                             |
| 表达式   | 加减乘除、取余、round、abs、coalesce、lower、upper、length、trim、substr、concat                             |
| 约束提示 | 根据可用元数据检查主键、必填列和关联编号。SQLite 支持部分单列整数外键预检查，最终以数据库校验为准            |
| 可视化   | 合并后端结构化图表与前端从回答表格、图表代码中提取的结果，去重并过滤合计行。饼图要求数值非负且至少一项大于零 |

新回复产生可用图表时，数据工作区会打开结果分析。希望提高出图成功率，可以明确类别、指标和图形，例如“按商品汇总销量，用柱状图按销量降序展示”。只有文字结论或缺少可识别数值列时，可能没有图表。

当前不支持跨表 JOIN、子查询、UNION、窗口函数、任意 SQL、建表或删表指令。文件入口支持上述两种文件，暂不支持通用图片、PDF、CSV 和旧版 `.xls` 作为对话附件。

### 模型与架构

通过 ModelBridge 接入 Ollama、OpenAI 兼容接口和 Gemini。模型目录由服务端配置，可为不同模型指定显示名、服务地址和超时时间。项目不内置模型权重或商业 API 额度。

前端使用 React、TypeScript 和 Vite。C++17 后端通过 HTTP 和 SSE 提供请求与流式回复，内部使用 brpc、Protobuf 和 etcd。MySQL 保存业务元数据，Redis 提供缓存，FastDFS 保存上传原件。七个业务服务共用一个镜像，分别启动和维护。

> 问题、表结构、样本和查询结果可能发送给模型提供商。处理真实数据前请确认授权，重要结论应与原始数据交叉核对。

<!-- 上传脱敏实拍图后，移除本段注释。可以只启用已添加的图片。
## 运行截图

### Excel 分析
![Excel 工作表、分析对话和图表](chat2data/docs/screenshots/excel.png)

### 数据库工作副本
![数据库修改计划与原表、备份表对照](chat2data/docs/screenshots/database.png)

### 普通对话
![Markdown 表格和对话界面](chat2data/docs/screenshots/chat.png)
-->

## 快速开始

**使用发布包**　从 [GitHub Releases](https://github.com/Dairenwen/chat2data-cpp/releases) 下载对应版本的业务镜像包及校验和，按[安装说明](RELEASE.md)加载。发布包需要单独拉取五个中间件容器使用的镜像。

**从源码构建**　推荐 Linux x86-64、Docker Compose v2、Python 3.9+、Git、Bash 和 tar。前端使用仓库内已构建的 `dist`，修改前端后请先[重新构建](chat2data/README.md#编译前端)。

```bash
git clone https://github.com/Dairenwen/chat2data-cpp.git
cd chat2data-cpp
./scripts/prepare.sh
python3 scripts/configure.py
```

填写 `config/docker/notify.flags` 中的 SMTP 账号和授权码。确认 `config/docker/ai-models.json` 中的 Ollama 模型可以访问，或改用自己的云端模型。私有配置仅保存在本机，具体字段见[部署指南](deploy/README.md)。

```bash
python3 scripts/configure.py --check
docker compose config -q
docker compose build gateway
docker compose up -d --no-build --wait
docker compose ps
```

打开 [http://127.0.0.1:9000](http://127.0.0.1:9000) 注册账号。默认只在宿主机回环地址开放网关。远程部署请先使用 SSH 隧道，公网访问须配置 HTTPS、访问控制和出站网络限制。

## 文档

- [部署、升级、备份与故障排查](deploy/README.md)
- [源码结构、构建与测试](chat2data/README.md)
- [项目设计](chat2data/docs/项目设计.md) · [数据库设计](chat2data/docs/数据库设计.md) · [接口设计](chat2data/docs/接口设计.md)
- [AI 子服务](chat2data/docs/AI子服务.md) · [数据库子服务](chat2data/docs/数据库子服务.md) · [文件子服务](chat2data/docs/文件子服务.md)

## 问题反馈

请在 [Issues](https://github.com/Dairenwen/chat2data-cpp/issues) 中提供版本、运行架构、复现步骤、预期行为和脱敏后的错误码。请勿上传真实数据、会话令牌、完整请求地址或密钥。

## 参与贡献

欢迎提交修复和改进。请说明改动影响的服务、验证命令和测试结果。涉及页面的改动请附脱敏截图，涉及接口的改动请同步更新协议和文档。

## 许可证

[GNU General Public License v3.0](LICENSE)

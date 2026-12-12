# RealmMesh

C++20 分布式游戏服务端框架：CMake 构建，Lua 写配置与业务规则，protobuf 线格式。项目文档（GLOSSARY、ADR、spec、architecture）用中文写，新增内容也用中文。

## 代码风格

本项目自写代码一律不写注释，包括应用入口、框架、业务逻辑、协议、配置、工具脚本和测试。用命名和测试表达意图，设计理由写进项目文档。第三方依赖沿用上游源码。

## 接手任务

从请求或已有 issue 中找出一条可观察的验收条件，定位对应实现和最接近的测试。例如，Lua 模块热更失败时，上一次成功加载的函数仍应可调用。维护者可以直接在对话里交代任务，也可以使用[协作任务模板](.github/ISSUE_TEMPLATE/development-task.md)。

| 任务 | 从哪里开始 |
|---|---|
| 给代码、测试、issue 或文档命名 | 查[领域词表](GLOSSARY.md)，用词条原词，避开各词条 `_Avoid_` 所列同义词。 |
| 决定实现位置或变更边界 | 读涉及该区域的 [ADR](docs/adr/)，发生冲突时在说明里点名该 ADR。新增文件、服务、模块或 Lua 规则按[代码归属](docs/agents/code-layout.md)落位。四层依赖只向下，由 `layering_guard_test` 守住。`framework/` 只放与游戏无关的代码，目录随实现建立。 |
| 改登录链、Scene 转移等跨服务流程 | 在[规格](docs/specs/)确认预期，在[架构](docs/architecture.md)确认已实现的职责，在[协议](docs/protocol.md)核对线格式。 |
| 改公共头、CMake、生成规则或测试夹具 | 先读[构建性能约束](docs/agents/build-performance.md)。 |

## 平台

Linux 是生产基线，始终编入 QUIC。macOS 是开发基线，安装 Homebrew `libmsquic` 后本地可验证 QUIC，采信结果前确认 configure 输出含 `realm_network: QUIC transport enabled`。其余 macOS 构建走 TLS/TCP。CI 以 `linux` job 验证 QUIC，`macos` job 只验证 TLS/TCP（ADR-0002、ADR-0012）。进入本机 Lima 或准备新机器时，见 [Linux 开发环境](docs/operations/linux-arm64-development.md)。

无 sudo 的 Linux 环境可将工具安装到仓库内 `.tools/`，环境变量和 Make 回退见 [README](README.md#构建)。

## 玩家数据

手动开发运行连远端共享 MongoDB（SSH 隧道 + TLS + 认证）：启动服务、排查 DB 连接或配置新机器前读 `docs/operations/shared-mongodb.md`，经 `scripts/with-shared-mongodb.sh` 启动。地址、凭据与 CA 留在仓库外，输出与提交中只写占位符。自动化测试只用夹具拉起的隔离本地 `mongod`。

## 测试与验证

- 添加测试、查找 Unit 目标或选择专项验收时，见[测试说明](tests/README.md)。
- 编辑循环用 `./scripts/test-fast.sh`（只建、只跑 `unit`）。阶段完成，或改了公共头、跨模块、网络、协议、存储行为时，`./scripts/build.sh` 全绿才算验证完成；未验证项在说明里列出。
- macOS CI 比开发机慢数倍：负载（连接数、迭代、载荷）在 `__APPLE__` 下缩小，Linux 保持全量。macOS CI 的 `Timeout` 也可能是测试崩溃后孤儿子进程占住 ctest 输出管道，先读日志再缩数据。
- 跑 CRAP（crapper）、重复代码（dryer）或变异测试（mutator）前读 `docs/agents/quality-checks.md`。

## 收尾

- 按验收条件给出实际运行的命令、平台和结果。交接未完成的工作时，给出第一个仍失败的用例或未验证的场景，以及复现入口。提交 PR 时按[交付模板](.github/pull_request_template.md)填写。
- **文档随代码**：改了已实现结构、线格式或领域词，同一个 PR 更新 `docs/architecture.md`、`docs/protocol.md`、`GLOSSARY.md` 与 README 实施状态表。
- **提交**：Conventional Commits，带 scope 与 issue 号，如 `fix(queue): persist issued positions across restart (#89)`。Issue 操作与分诊标签见 `docs/agents/issue-tracker.md`、`docs/agents/triage-labels.md`。

## 代码检索

接入 `codebase-memory-mcp` 时，用 `search_graph` 找符号、`trace_path` 查调用、`get_code_snippet` 读实现。用 `check_index_coverage` 核对相关路径，直接读源码补齐索引缺口。拉取变更后跑 `index_repository`（增量）。查字面量、`third_party/` 或在无图谱的环境工作时，用 `rg` 检索并打开命中的源码与测试。

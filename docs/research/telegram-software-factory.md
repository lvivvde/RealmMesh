# RealmMesh 软件工厂选型：需求、验证、审查与交付

调研日期为 2026-11-21。入口和编码执行器沿用用户选定的组件。选型重点是由谁维护需求和任务、由谁独立验证交付，以及失败或返工怎样回到同一条记录。以下依据维护者文档选型，尚未在 VPS 安装候选产品。

## 大厂正式产品选型

首选 GitHub Issues、Projects、Actions 和受保护分支。RealmMesh 已在 GitHub 使用 PR 触发的 Linux 和 macOS 工作流。建议用 Issue 记录需求与验收条件，Projects 展示状态，PR 绑定提交和 CI 结果，为 main 配置必需检查。本地 worker 接单、CI 失败后携日志退回及重试上限仍需接入。公开仓库的 PR 使用托管 runner，VPS 保留给受控任务与目标机器验收。 [项目 CI](https://github.com/lvivvde/RealmMesh/blob/main/.github/workflows/ci.yml) · [Projects 自动化](https://docs.github.com/en/issues/planning-and-tracking-with-projects/automating-your-project/using-the-built-in-automations) · [分支保护](https://docs.github.com/en/repositories/configuring-branches-and-merges-in-your-repository/managing-protected-branches/about-protected-branches)

若需要独立的企业需求管理产品，Azure DevOps Services 的 Boards 可关联现有 GitHub 仓库、工作项和 PR；若愿意集中到另一套代码托管平台，GitLab 的合并请求可比较源分支与目标分支的 JUnit 测试结果。[Microsoft 官方文档](https://learn.microsoft.com/en-us/azure/devops/boards/github/?view=azure-devops) · [GitLab 测试报告](https://docs.gitlab.com/ci/testing/unit_test_reports/)

## 社区实现与方法参考（不列入大厂产品候选）

| 层次 | 候选 | 能直接承担什么 | RealmMesh 需要补什么 |
|---|---|---|---|
| 需求与设计 | BMAD Method 或 GitHub Spec Kit | BMAD 可产出需求简报、规格、架构等阶段工件；Spec Kit 将功能规格延续到计划、实现与收敛 | 二选一，将功能规格和验收用例关联到 GitHub issue。小改动可沿用现有 issue。它们的工件本身不能证明某次 Linux 编译或运行成功。[BMAD](https://github.com/bmad-code-org/BMAD-METHOD) · [Spec Kit](https://github.com/github/spec-kit) |
| 交付执行 | iradulovic/software-factory | GitHub issue 接单、隔离分支、运行凭证、独立验证、审查返工、PR、CI/合并决策 | 配置 C++ 项目验证入口、产物与日志、联调及发布。官方上手主线偏 Windows，依赖 .NET 10、Node 24+、PostgreSQL 和 Compose，4 GiB Ubuntu 的完整流程需先验收。[项目说明](https://github.com/iradulovic/software-factory) |
| 轻量任务编排 | Hermes Kanban | 单机 SQLite 看板、依赖、状态、工人运行记录、审查退回、任务 worktree、阻塞通知 | 项目自行写验证步骤，把具体提交、测试报告和独立审查结果绑定；工程流程的定制量比专用工厂大。[看板](https://hermes-agent.nousresearch.com/docs/user-guide/features/kanban) · [审查与状态契约](https://hermes-agent.nousresearch.com/docs/user-guide/features/kanban-worker-lanes) |
| 通用组织管理 | Paperclip | 目标与任务树、执行锁、预算、审批、可选隔离工作区和运行审计。已有 Hermes 双向集成 | 若要管理多个项目、角色和预算可考虑。为每种仓库定义可验证的交付物、CI 状态及部署门槛，保持一个权威任务系统。[仓库](https://github.com/paperclipai/paperclip) · [Hermes 集成](https://github.com/paperclipai/paperclip/blob/master/packages/adapters/hermes/README.md) |

Vibe Kanban 有开发看板和代码审查界面，但原运营方已宣布停止运营；采用社区分支应单独核实维护者和服务端能力。[官方公告](https://www.vibekanban.com/blog/shutdown)

## 工程阶段与可验收结果

| 阶段 | RealmMesh 的通过条件 |
|---|---|
| 需求与计划 | issue 关联中文规格、验收场景及涉及的 ADR；人确认可开发后进入 ready。 |
| 开发与构建 | 每个任务使用独立 worktree，记录基线和待验收 SHA。开发循环跑快速单测，在同一提交执行完整构建。 |
| 运行与测试 | 独立验证者执行 Linux 构建和测试；涉及在线链路时运行真实登录/运行验收，保存日志、退出码和复现命令。 |
| 审查与返工 | 验证失败附证据回到原任务；通过后由评审对照规格和差异，要求修改时在原 PR 继续。 |
| 合并与交付 | 将完整测试结果绑定到 PR 的当前 SHA；人工确认后合并。部署需独立记录版本、服务健康和回滚目标。 |

## 一次可验收的试点

下面是项目接入设计，编译结果与状态之间的硬性约束需要配置和实测。建议只启一个编码 worker，同时只跑一个完整 C++ 构建。

1. 选择一个可测试的小改动，建立一条带需求、验收条件和运行场景的 issue，明确哪个状态代表需求已准备好。
2. 从指定主干提交建任务分支和独立 worktree。Pi 或 Codex 修改代码、运行仓库的快速单元验证。记录实际提交 SHA，交给独立的验证步骤。
3. 在同一提交上调用仓库的 scripts/build.sh，使用测试夹具及隔离 MongoDB。按验收要求执行相关登录流程并记录退出码、日志和耗时。现有主干验证命令会切回公开 main，用它验证未合并分支会测试到错误版本。[项目验证入口](https://github.com/lvivvde/RealmMesh/blob/main/scripts/build.sh)
4. 先用一项刻意失败的测试验证回报链，检查 任务是否记录错误、提交号和日志位置，再修复并重测。全量成功后进人工审查，批准后发布 PR 或合并；业务服务的启停作为另一个明确动作。
5. 已知 VPS 全量基线在提交 4ad46e5 为 825/826，M3 万人取号单独复测也失败。遇到同一失败应附基线供审查，保留未通过状态；不能把编码 worker 的“完成”当成测试成功。读取公开主干可匿名，写 issue、推任务分支和开 PR 需另配对应仓库权限。此前停机的联调实例不参与本次选型。

首轮验收看四个结果：需求能追踪到任务号和 PR；任务分支实际被编译；一次失败能阻止完成并触发返工；人工批准前主干和部署版本不动。先跑通一张卡，再决定是否需要 Paperclip 的多执行器和预算管理。

## 复用已有的 Symphony 资料

用户的公开 ai-workflow 仓库已收录 Symphony 源码快照。上游规格把工单工作区、有限并发、重试和重启恢复交给编排器，通过仓库内的 WORKFLOW.md 版本化执行策略。工单写回、PR 处理和验收规则由接入方定义。对 RealmMesh，它适合希望自行掌控流程的一条路线；若主要目标是直接使用一整套独立验证和返工流程，优先评估 GitHub 原生交付流程。[已有资料](https://github.com/lvivvde/ai-workflow) · [Symphony 上游规格](https://github.com/openai/symphony/blob/main/SPEC.md)

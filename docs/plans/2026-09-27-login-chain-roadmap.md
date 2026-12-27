# RealmMesh 接入链与参考业务路线图

- 日期：2026-09-27
- 状态：规划确认；阶段 0 的 Admission Grant 迁移（#82）与阶段 1 的 macOS 登录闭环（#89、#90）已实施。#90 在 2026-09-30 通过 536 条全量用例，并由 `scripts/run-macos-login-acceptance.sh` 重复验证 TLS/TCP 闭环、故障恢复与 L1 soak
- 实施节奏：单人逐步交付；每一步产出可重复运行的验收证据
- 第一验收环境：macOS 本机四服务多进程、真实 TLS/TCP 与 etcd，账号拉取使用可控数据桩

## 已有基础与边界

### 2026-10-17 进度校准

阶段 0–1 已按既有记录完成；阶段 2 的 #91 已关闭，但 Linux M1–M4 仍只有
[规格列明的 CI 缩减基线](../specs/2026-10-01-linux-login-chain-m1-m4.md)，不代表专用容量或
跨机器验收。阶段 3 的 #92、#93、#98、#99 已落地：生产接线使用 MongoDB，Realm 已有
选角与训练。四层依赖迁移（#152）也已完成，当前基线见 README 实施状态与 ADR-0014。
下文“现有代码”与文件路径记录的是 2026-09-27 至 09-30 的历史基线，不能当作当前待办。

### 2026-10-23 进度校准

Scene阶段4已完成：[父任务#160](https://github.com/lvivvde/RealmMesh/issues/160)与S1–S5均已关闭，
S5由[PR #174](https://github.com/lvivvde/RealmMesh/pull/174)合并。双平台全量、各三轮Scene及
Linux QUIC/M1–M4与CI的冻结版本/环境/归档SHA256见[最终验收记录](../research/scene-s5-acceptance-2026-10-23.md)。
这些结果不代表跨机器Scene业务或玩法容量。

### 阶段 5 进度

[独立 Chat 在线频道与故障隔离](../specs/2026-10-23-chat-reference-loop.md)由
[父任务 #175](https://github.com/lvivvde/RealmMesh/issues/175) 跟踪。规格 PR #181 和 C1–C4 已合并。
C1–C3（#176–#178）实现线协议、独立 Chat 服务、Realm 异步路由和参考客户端。
[C4 #179](https://github.com/lvivvde/RealmMesh/issues/179) 覆盖双 Scene、双 Chat 下的转场与故障隔离。
[C5 #180](https://github.com/lvivvde/RealmMesh/issues/180) 已提供组合故障矩阵和统一验收入口。
阶段结论仍待按下文的完成条件核实。

### 2026-12-26 持久发号和好友玩家端

Queue Scheduler 在原有崩溃恢复边界内合并提交并发取号请求。逐号事务、批量事务和默认帧率的 HTTPS 对照见[持久发号实测](../research/queue-issuance-2026-12-26.md)。[第二批多副本验收](../research/queue-replicas-2026-12-26.md)覆盖同机三个 etcd 投票成员、选主、失去多数和冷备切换。

[第三批实测](../research/queue-vm-entry-2026-12-26.md)在独立 Linux 虚拟机间启用双向 TLS 复制，再通过四个真实服务、唯一账号、隔离 MongoDB 和在线额度核对实际入场。虚拟机仍共享物理磁盘和处理器。跨物理机与百万登录待独立验收。

玩家可在选角后通过同一 Realm Session 查询、修改好友关系和订阅好友通知。参考客户端和[网页演示](../operations/browser-demo.md#管理好友)均使用[好友玩家协议](../protocol.md#好友玩家协议)。好友服务仍独占名单和幂等记录的写入。第二批增加了选角会话的短租约，只有好友名单能展示在线状态。离线期间收到的申请在重新订阅时汇总提示。

### 初始基线（历史记录）

现有代码覆盖 Login Verifier、Queue Scheduler、Gateway Login Pipeline、Realm 的 EnterRealm 兑换，以及客户端 Login Chain。Gateway 的生产接线使用 etcd 共享的 Admission Grant 消费存储；存储不可用时拒绝新的准入，遵循 [ADR-0009](../adr/0009-identity-bound-admission-grant.md)。Admission Grant 迁移已在 2026-09-30 重新构建并跑通全量测试（真实 etcd、真实 TLS/TCP 的多进程服务组），此前的旧构建产物不再作为验收依据。

仍需面对的实际边界：

- Gateway 生产装配仍使用固定延迟并成功的 `DelayedAccountFetchPort`，尚未拉取真实账号数据。见 `framework/service_host/src/service_host.cpp` 与 `game/gateway/src/account_fetch_port.cpp`。
- Queue 已在 #89 中把每次登录尝试的发号映射与递增后的快照合入同一笔 etcd 事务，响应前提交；响应丢失先回读，进程重启可恢复原号。当前本机 Debug + 单节点 etcd 同步路径实测约 200 次/s，只证明恢复语义，不证明约 1700 次/s 容量目标；批提交或权威存储重选留待 #91 的目标 Linux 负载验收。
- Realm 当前完成票据验讫、内存会话与心跳；没有选角或游戏消息处理。见 `framework/service_host/src/service_frame.cpp`。
- `loadgen` 的 `full` 登录目标已单列 Realm 入场成功、失败与延迟；macOS 验收脚本把六阶段结果、配置哈希和原始日志写入 `build/dev/acceptance/`。见 `tools/loadgen/src/loadgen.cpp` 与 `scripts/run-macos-login-acceptance.sh`。
- [README](../../README.md) 与[旧登录链规格](../specs/2026-09-12-login-chain-surge.md)的部分段落仍描述 `admitted` Queue Number；现行决策是独立 Admission Grant。旧规格中的容量推演属于假设，不能当作实测结论。

## 实施顺序

### 0. 收束当前 Admission Grant 迁移（[#82](https://github.com/lvivvde/RealmMesh/issues/82)）

1. 在当前工作树重新配置、构建并运行相关单测、集成测试和全量 `ctest`，记录结果；旧 `build/dev` 的测试列表不能代表当前源码。
2. 验证身份 Token、Queue Number、Admission Grant 不可互换；跨身份拼接、重复准入、共享存储不可用都被拒绝；正常情况下 Gateway 到 Realm 的路径可完成。
3. 更新 README、协议/架构说明及旧规格的修订注记，使术语与 [GLOSSARY.md](../../GLOSSARY.md)、ADR-0009 一致，保留历史决策的可追溯性。

**完成条件：** 当前源码的构建和测试结果可复现，文档不再把 Queue Number 写作网关准入凭据。此阶段完成前不开始依赖新凭据语义的端到端验收。

### 1. macOS 本机登录闭环（[#89 取号恢复](https://github.com/lvivvde/RealmMesh/issues/89) → [#90 全链验收](https://github.com/lvivvde/RealmMesh/issues/90)）

按以下顺序交付小增量：

1. **取号恢复语义。** 明确序号、`identity_jti` 幂等映射与放行水位各自的权威存储和提交顺序；比较持久化方案及约 1700 次/秒取号目标的写入成本，再选择实现。发号响应前必须达到已定义的持久化边界。验收包括 Queue 在两次放行之间重启后号码不重复、同一登录尝试重复取号仍得到原号码、既有号牌不会丢位次。
2. **确定性全链路用例。** 在本机启动真实 Login Verifier、Queue、Gateway、Realm 和 etcd，以可控账号及拉取桩驱动 `verify → tickets → progress/me → Admission Grant → Gateway Handoff → EnterRealmAccepted`，随后验证 Realm 会话心跳与正常断开。用固定测试数据和隔离端口让用例可反复运行；跨进程或占端口测试按 `tests/README.md` 标为 `integration`。
3. **故障与恢复矩阵。** 注入 Queue 重启、Gateway/Realm 退出、etcd 暂时不可用、超时及凭据重放；逐项核对客户端终态、重新取号/重新登录规则、准入失败关闭、额度回收与服务恢复后的再次成功。对已成功消费但响应不确定的情况，遵循 ADR-0009 的至多一次语义，不许用回退路径重复放行。
4. **验收报告。** 为完整登录结果记录 Realm 入场成功/失败与延迟，连同现有 verify、tickets、poll、attach、handoff 指标给出一份可重复运行的本机报告和运行命令。报告明确 macOS 只验证 TLS/TCP，账号拉取仍是可控桩。

**完成条件：** 新构建上主路径和故障矩阵稳定重复通过；Queue 重启不重号、不丢同一登录尝试的幂等结果；Realm 入场、心跳和断开有自动化证据。此结果只证明本机登录契约，不宣称真实存储或百万容量。

### 2. Linux 接入可靠性与 M1–M4 负载（[#91](https://github.com/lvivvde/RealmMesh/issues/91)）

1. 在 Linux 验证 QUIC 与 TLS/TCP 两条路径、竞速降级规则、真实证书校验和多进程部署；随后扩到跨机器的服务发现、etcd TLS/认证、故障切换和停机恢复。
2. 以[登录链规格](../specs/2026-09-12-login-chain-surge.md)中的 M1 soak、M2 放行、M3 轮询、M4 故障注入为验收框架。给每级补齐可执行命令、输入规模、延迟/错误/资源门槛、采集方式和重复次数；门槛以实际环境和测量结果校准。
3. 在负载下验证 Queue 发号持久化成本、Grant 集群单次消费、Gateway/Realm 额度收敛、进程故障后的恢复，并据实测调整批次、轮询和告警参数。

**完成条件：** Linux 的 QUIC/TLS 行为和 M1–M4 各有可复现报告；报告列出硬件、拓扑、版本、配置、失败注入和结果。云端百万 M5 不计入本阶段完成条件。

### 3. 真实账号与角色数据、选角（[#92 数据](https://github.com/lvivvde/RealmMesh/issues/92)、[#93 角色业务起点](https://github.com/lvivvde/RealmMesh/issues/93)）

1. 先确定账号、角色各自的事实来源、身份键、并发更新与封禁状态传播语义，再按读写模式、恢复目标和压测要求选择数据库/缓存。若取舍难以逆转且有真实备选方案，再记录 ADR；不预先指定产品。
2. 用持久实现替换 `ConfigAccountStore` 的示例账号来源与 Gateway 的 `DelayedAccountFetchPort`，保持现有接口边界。实现有界并发、超时、重试、回压和故障注入；确保数据错误不会被当作拉取成功。
3. 建立角色数据模型与 Realm 入场后的加载路径，完成角色列表、创建、选择，验证身份与角色归属、重启恢复、迁移及数据源不可用时的行为。用相同 `full` 路径重跑 Linux 登录链验收，区分模拟拉取与真实数据结果。

**完成条件：** 账号和角色不依赖进程内样例数据；Gateway 实际读取并校验，同一账号能在 Realm 列出、创建、选择自己的角色；重启与数据故障均有测试及指标。

### 4. 多实例 Scene 参考业务（已完成）

执行契约与依赖顺序见 [2026-10-17 Scene 参考业务规格](../specs/2026-10-17-scene-reference-loop.md)。
首版的持久写入边界见 [ADR-0015](../adr/0015-scene-confirmed-location-and-binding.md)，
不把 Redis 接入作为本阶段前置条件。

Realm 保持客户端长连接和角色入口，将场景指令路由到独立的 `scene` 服务身份。一个
`scene` 身份可启动多个实例，各自承载场景分片；地图本身不成为服务身份。先明确角色、
会话、场景分片、已确认落点和唯一场景归属的权威边界，再完成以下可重复用例：

1. 两名玩家进入同一场景，移动后互相看到状态；至少两个 Scene 实例存在，并完成跨实例转场。
2. 运行中加入 Scene 实例可承载新场景；停用实例时排空并转移其场景，不要求全站重启。
3. 一个 Scene 实例退出时其他场景继续运行；受影响玩家重新入场后恢复已确认的角色落点，不能同时归属两个场景。

**完成条件：** 本机多进程自动化验收覆盖移动可见、转场、动态加入、排空、故障隔离与重新入场恢复。此结果不宣称已验证 Scene 业务的跨机器部署或玩法负载容量。

### 5. 独立 Chat 在线频道与故障隔离

客户端选角后复用 Realm Session。两个 Scene Channel 和一个 Realm Channel
由同一个 Realm 进程按静态配置路由到至多两个 Chat 实例。每个频道只有一个排序者，故障时不改投另一实例。
按[已接受的 ADR-0016](../adr/0016-chat-online-channel-order-and-receipt.md)，`Accepted` 仅表示 Chat 已在内存中受理消息，
不保证全员送达或持久保存。收到 `Unknown` 后可查询最后回执，或在原资格和原轮次内用同号、原文显式重试。

[双承载旅程](../../tests/README.md#chat-c4-双承载验收)核对跨 Scene 的 Realm Channel 顺序。
转场、同分片重建和排空后，旧 Scene Channel 资格失效，Realm Channel 资格保持。
单个 Chat 故障时，受影响频道明确报告不可用，另一实例承载的频道、移动、转场、训练和心跳继续。
同名 Chat 重启后，成员重新加入，从新轮次的加入水位开始接收。

在仓库根目录运行 `./scripts/run-chat-acceptance.sh --preset dev --jobs 4` 执行一轮
[C1–C5 本机多进程验收](../../tests/README.md#chat-c5-组合故障与阶段总验收)。
报告分别核验服务端 TLS 出站满额和参考客户端通知缓存溢出，保留数据库核对、进程与监听回收、
HTTP 指标和原始日志。缺项、跳过、失败或运行中源码变化均返回非零。

**阶段验收** 要求 macOS 和 Linux 当前源码全量、两平台各三轮完整 Chat 验收、既有 Scene 回归、
Linux QUIC 与 M1–M4、双平台 CI 全部通过。还须完成 Standards 与 Spec 双轴复审、同步文档，
保留成功和失败记录、可定位的归档及其 SHA256。上述条件满足且 C5 合并后才能关闭 #175。
该阶段不验证跨机器聊天或玩法容量。

### 6. 云端百万 M5 单独验收（[#94](https://github.com/lvivvde/RealmMesh/issues/94)）

[本地准备与批准清单](../operations/m5-preparation.md)涵盖隔离回环、账号分片、输入冻结和报告核对。
云端实验、故障演练和费用仍待专项批准，#94 保持开放。

真实数据、Scene 与 Chat 参考路径稳定后，核算环境预算、流量生成能力、CDN 与边缘条件和可观测成本。
获批后按[规格目标](../specs/2026-09-12-login-chain-surge.md)测量放行时长、位次保持、故障恢复及最终 Realm 连接容量。
M1–M4 或本机结果不能替代 M5。M5 不代表百万玩家移动或聊天容量。

## 决策点与维护规则

- **取号权威存储：** 阶段 1 开始时比较可用方案，给出崩溃一致性与吞吐证据，再定实现。不能仅凭目前的放行快照宣布取号持久化。
- **真实数据源：** 阶段 3 开始时决定账号和角色存储技术、迁移与缓存策略；第一阶段的数据桩只用于接入契约验收。
- **ADR 与术语** 统一用[领域词表](../../GLOSSARY.md)中的 Queue Number、Admission Grant、Edge Session、Login Chain、Scene Binding、Chat Membership 和 Chat Receipt 等术语。遇到难逆转、非显然且有实际备选方案的取舍时，补充 ADR。
- **目标范围** 以 [README 必做路线图](../../README.md#必做路线图)为准，[架构文档](../architecture.md#目标业务拓扑规划中)说明目标服务边界。[好友服务](../specs/2026-11-07-friend-service.md)单独跟踪。邮件、FPS 大厅/匹配/房间、聊天历史和离线补投仍属候选，不预建服务目录或身份。
- **Issue 跟踪** 沿用阶段 0 的 #82、阶段 1–2 的 #89–#91 和阶段 3 的 #92、#93。#88 的 L1 soak 重试缺陷曾阻塞 #91。阶段 4 的 #160 已完成。阶段 5 由 #175 汇总 C1–C5（#176–#180），阶段 6 由 #94 跟踪。实时状态以 GitHub 为准。

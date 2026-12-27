# RealmMesh

RealmMesh 是一个 C++20 分布式游戏服务端框架。接入侧的目标场景是**瞬时登录洪峰**：
百万级客户端在分钟级窗口内同时发起登录，系统按准入额度有序放行，不雪崩、不丢位次。
业务侧将以一条轻量 MMO 参考链路验证服务拆分、跨进程路由、持久化与故障隔离；
下文的“必做路线图”列出分阶段目标；当前交付范围以“实施状态”为准。

接入链路按「健全 → 排队 → 网关管线 → 直连业务服」分层：

```mermaid
flowchart LR
    C[客户端] -->|HTTPS + 凭据| Edge["边缘 CDN/WAF<br/>验签放行 · DDoS"]
    Edge -->|HTTPS 回源| LV[登录健全服<br/>login_verify]
    LV -->|身份 Token| C
    C -->|HTTPS + 身份 Token| QS[排队调度服<br/>queue]
    QS -->|号牌 · 放行时 Admission Grant| C
    C -->|QUIC 主 / TLS·TCP 降级 竞速| GW[网关<br/>gateway · 登录管线]
    GW -->|EnterRealm 票据 + 业务端点| C
    C -->|竞速 直连| RL[业务服<br/>realm]
    RL <-->|选角后 · mTLS| FS[好友服务<br/>friend]
    FS <-->|Lease / Watch| Etcd
    LV & QS & GW & RL <-->|Lease / Watch| Etcd[(etcd v3)]
```

- **登录健全服 `login_verify`**：无状态、可水平扩展，只回答账号是否有效（有效/封禁/
  白名单），签发身份 Token（JWT/EdDSA）并暴露 JWKS。
- **排队调度服 `queue`** 将并发取号请求合并提交，一笔 etcd 事务最多处理 32 个请求。
  持久确认后才签发号牌。响应丢失或进程重启后可按同一未过期身份找回原号。放行仍受准入额度约束。
- **网关 `gateway`**：只承载登录管线。Edge Session 三阶段
  `pending → fetching → handed-off`；拉取账号数据完成后下发 EnterRealm 票据与业务服
  端点，不中转业务流量。
- **业务服 `realm`**：EnterRealm 票据兑换点与客户端长连接落点；Realm Session 内完成
  角色列表、创建、选择与训练（Lua 规则，序号幂等），同账号新会话顶掉旧会话；选角后可显式进入 Scene。
- **场景服务 `scene`**：独立 mTLS 服务，支持进入、移动互见、双实例转场、动态承载与排空；
  Realm 持久确认后才广播。独立 Chat 已有服务、排序者、Realm 异步路由、双承载转场隔离与 C5 组合故障验收入口；Chat Accepted 不写持久消息。
- **好友服务 `friend`** 管理跨 Realm 的好友申请队列、好友名单和好友黑名单。玩家选角后可查看好友在线状态和接收申请通知，Realm 经独立 mTLS RPC 调用好友服务。
- **边缘 CDN/WAF**：只定契约（验签放行、DDoS 防护），不在本仓库实现；边缘验签是
  能力分级优化，健全服/排队服/网关的本地验签不可省略。
- 业务消息为 4 字节大端长度 + Protobuf `Envelope`（上限 64KiB）；不支持裸 TCP/UDP、
  KCP、自研传输加密或逐消息协议回退。

设计与术语：[架构规格](docs/specs/2026-09-12-login-chain-surge.md)、
[ADR-0004](docs/adr/0004-identity-token-jwt-eddsa.md)、
[ADR-0005](docs/adr/0005-gateway-login-pipeline-direct-connect.md)、
[ADR-0006](docs/adr/0006-stateless-queue-number.md)、
[ADR-0007](docs/adr/0007-self-built-minimal-http1-stack.md)、
[GLOSSARY.md](GLOSSARY.md)、[架构文档](docs/architecture.md)、
[协议文档](docs/protocol.md)、[分布式日志架构](docs/logging-architecture.md)、
[observability development stack](deploy/observability/README.md)。

## 文档导航

| 要做的事 | 入口 |
|---|---|
| 把开发任务交给 AI，或接手它做了一半的改动 | [协作入口](AGENTS.md)、[任务模板](.github/ISSUE_TEMPLATE/development-task.md)、[公开案例与选用理由](docs/research/ai-collaboration.md) |
| 理解领域词、当前结构与线协议 | [GLOSSARY](GLOSSARY.md)、[架构](docs/architecture.md)、[协议](docs/protocol.md) |
| 查阅设计取舍与交付计划 | [ADR](docs/adr/)、[接入与参考业务路线图](docs/plans/2026-09-27-login-chain-roadmap.md) |
| 构建与启动开发服务 | 下文“构建”“开发证书与密钥”“运行” |
| 配置共享开发数据库 | [共享 MongoDB](docs/operations/shared-mongodb.md) |
| 使用 Linux 开发环境 | [Linux ARM64 开发说明](docs/operations/linux-arm64-development.md) |
| 验收 Scene 进入、移动、转场与恢复 | [Scene 运行说明](docs/operations/scene-reference-loop.md) |
| 修改代码、运行测试与质量检查 | [代码归属](docs/agents/code-layout.md)、[构建性能约束](docs/agents/build-performance.md)、[测试说明](tests/README.md)、[质量检查](docs/agents/quality-checks.md) |
| 查看日志、指标与告警 | [日志架构](docs/logging-architecture.md)、[可观测性开发栈](deploy/observability/README.md) |

## 实施状态

规格本身仍是评审稿；下表"已实现"指代码、配置与测试均已落地。
网关准入凭据是绑定身份的 **Admission Grant**；排队号牌只用于排位与找回，网关不接受
号牌（[ADR-0009](docs/adr/0009-identity-bound-admission-grant.md)、
[协议文档](docs/protocol.md#凭据链与网关-attach)）。阶段 0 的收束范围与完成标准见下方
必做路线图。

| 范围 | 状态 |
|---|---|
| 浏览器 MMO 客户端：注册、选角、双场景实时移动与切换、NPC 交谈和训练、训练徽记兑换营地补给包、跨场景送信任务、角色背包、训练徽记与星图拓片换装、双人组队、邀请提醒、队友所在场景、实时换装展示与跨场景会合、可实时查看上榜角色换装的 Realm 经验榜 | 已实现，[本机启动与验收](docs/operations/browser-demo.md) |
| 传输基座：QUIC + TLS 1.3、客户端竞速与降级分类 | 已实现 |
| 凭据编解码：极小 JSON（#37）、EdDSA JWT 与 JWKS（#38） | 已实现 |
| HTTPS 服务边：有界 HTTP/1.1 解析与 TLS 传输（#39） | 已实现 |
| 集群：etcd v3 注册/发现、实例额度上报（`conn_free`/`fetch_free`） | 已实现。每个订阅按序交付快照，刷新失败时保留上一次完整快照。实例和额度在同一事务续约，回执丢失时核对租约归属。 |
| AccountStore 抽象（#40）；MongoDB 为权威来源，配置账号表仅用于空库首次导入 | 已实现 |
| 登录健全服 `login_verify`（#41） | 已实现。`verify_busy_total` 单独记录验证工作者未接收请求而返回 `503` 与错误码 `1005` 的次数，[实际入场报告](docs/operations/login-entry-acceptance.md)按轮计算增量。 |
| 排队调度服 `queue`（#42） | 已实现有界异步批量发号、同批共享进度、原号找回和崩溃恢复。[单节点](docs/research/queue-issuance-2026-12-26.md)、[同机三成员](docs/research/queue-replicas-2026-12-26.md)及[跨虚拟机](docs/research/queue-vm-entry-2026-12-26.md)验证了持久发号，三成员覆盖选主和失去多数票。 |
| 网关三阶段管线与实例额度聚合（#43） | 已实现。正常提交准入消费时，以一笔 etcd 事务核对预留值和租约并写入消费结果。 |
| 限流拉取管线（#44） | 已实现 |
| handoff 与 EnterRealm 签发（#45） | 已实现 |
| 业务服 EnterRealm 兑换与直连入场（#46） | 已实现 |
| 指标、告警与仪表盘（#47），含 Realm 与 Scene 帧耗时及超帧次数（#170）、L1 定向压测与 `realm_mesh_loadgen`（#48） | 已实现 |
| [实际入场压测](docs/operations/login-entry-acceptance.md) | 四个服务使用隔离 MongoDB、实际准入额度和可选的跨虚拟机 etcd。分片支持错峰起跑和并发收尾心跳。连续可重试的 Attach 失败触发逐次退避，本地等待最多持续到 Admission Grant 到期。[实测](docs/research/queue-vm-entry-2026-12-26.md#实际入场)覆盖 250 与 512 账号的重试对照，以及 1024、2048、4096 账号分别保持 120、60、30 秒，单列共同在线时长。[4 GiB VPS 回环](docs/research/queue-vm-entry-2026-12-26.md#vps-登录验证繁忙与起跑节奏)调整起跑节奏后，2048 人和 [2560 人](docs/research/queue-vm-entry-2026-12-26.md#vps-2560-人连续三轮)各三轮全员完成。2560 人组有两次额度发布失败，4096 人原方案未全员完成。 |
| [云端百万登录的本地准备](docs/operations/m5-preparation.md)（#94） | 可离线划分账号、冻结输入、核对含 Realm Session 保持的分片报告。云端验收待专项批准。 |
| 客户端状态机与自适应轮询（#49） | 已实现 |
| 退役旧 Login 链路（#50） | 已实现 |
| 身份 Token 回放守卫收敛（#63）、客户端真实兑换口（#64） | 已实现 |
| 权威玩家数据源：MongoDB 副本集取代 SQLite（#99） | 已实现 |
| 玩家数据事务有界重试（#186） | 已实现事务体与提交共享预算、未知提交只重试提交及连接池等待上限；真实故障与 Realm `3010` 回读验证见[测试说明](tests/README.md#玩家数据事务故障186) |
| 登录链玩家数据加固：验签与 Realm 角色复核移出事件线程、Realm 必须配置数据源、`1007`/`1008` 分流、网关拉取超时与并发（#98；Realm 入场角色复核已由 #93 移除） | 已实现 |
| Realm 最小业务闭环：票据不再带角色、Realm Session 选角/游戏中阶段、角色列表/创建/选择、Lua 训练规则与序号幂等、同账号新会话顶替旧会话、客户端 Realm API（#93） | 已实现 |
| 共享临时开发库：TLS/认证、SSH 隧道与仓库外私有配置 | 已实现，见[连接说明](docs/operations/shared-mongodb.md) |
| Linux ARM64 开发环境：依赖安装、QUIC 与原生构建 | 已验证构建及四进程登录链；首次集成测试 142/143 通过，fd 断言有一次偶发失败，见[验证记录](docs/operations/linux-arm64-development.md) |
| 构建优化 P5：原生 ccache AUTO/ON/OFF 与 CI 可信缓存（#124） | 已接入；配对结果、完整验证与待验收项见[阶段报告](docs/research/build-optimization-results.md) |
| 构建优化 P6：双平台最终复测与有界后续（#129） | 已复测；首批未验收通过，热完整入口超过回退上限，Linux VM 时钟异常已定位并按完整组重跑；测试合集变化与后续范围见[阶段报告](docs/research/build-optimization-results.md#p6双平台最终复测与有界后续决策129) |
| MongoDB 测试夹具初始化与 CTest 运行内复用（#119） | 真实副本集按 CTest 运行复用、每例数据库隔离；完整同合集中位缩短 Mac 11.59% / Lima 10.38%，两平台同期 R0 × 1.05 上限通过；保留全部守卫、截止时间与回退，采用已确认的双重收束口径，见[报告](docs/research/build-mongodb-ctest-fixture-119.md) |
| 开发 Supervisor 停止信号与进程回收（#143/#129） | 已修复解析竞态及 wait 再次中断后的提前清理；逆序停止与真实进程回收证据见[诊断记录](docs/research/dev-services-signal-stop.md) |
| 四层依赖方向（ADR-0014）第 1–5 步：客户端库 `framework/client` 迁入 `game/client`；Gateway 来源地址归一化与凭据入口拆头；边缘连接运行时迁入 `framework/edge`（`EdgeRuntime`、Edge Connection）；通用 `ServiceHost` + `ServiceModule` 注册表，`ServiceType` 改为字符串，四个服务模块迁入各自服务目录，`ServiceFrame` 拆为 `GatewayFrame` 与 `RealmFrame`（#152） | 已完成，`framework/service_host` 不依赖任何 `game/*`，Realm 不依赖 `game/gateway`；`layering_guard_test` 白名单已清空并移除，任何反向依赖都直接失败 |
| Realm 角色数据请求截止（#186） | 已覆盖角色列表、建角、选角、训练、送信、换装与补给兑换。默认 6 秒总预算内预留 1 秒回收工作进程。超时回 `3010`，写入结果可按原业务身份确认。[范围与故障验收](docs/specs/player-data-request-deadline.md)、[ADR-0019](docs/adr/0019-isolated-character-creation.md) |
| Scene 参考业务：协议与持久边界、双人移动互见、双实例转场、动态加入与排空 | [规格与任务拆分](docs/specs/2026-10-17-scene-reference-loop.md)已完成；S1 协议/编解码与 MongoDB 场景条件写原语（#161）已实现；S2 独立 Scene、双人移动互见与 mTLS 已实现（#162）；S3 双实例转场与归属恢复已实现（#163）；S4 动态加入、共享分片承载 CAS、同分片重建与有身份校验的排空已实现（#164）；S5 组合故障矩阵、真实背压与严格验收已完成并合并（#165、PR #174）；[双平台全量、各三轮验收与归档记录](docs/research/scene-s5-acceptance-2026-10-23.md) |
| Friend Service 与玩家端 | [参考客户端](game/client/include/realmmesh/game/client/friend_session.hpp)和[浏览器演示](docs/operations/browser-demo.md#管理好友)支持跨 Realm 离线申请、拒绝后重申、同意、交叉申请自动同意、双向删除、拉黑和解除。好友名单显示在线状态，可订阅待处理申请数及名单变化。单个损坏的名单不阻断同批续期，浏览器在通知查询遇忙时补读一次。三类名单各可配置 1 至 256 项。Realm 绑定已选角色，多实例切换时可按原修改编号确认结果。[好友服务规格](docs/specs/2026-11-07-friend-service.md) |
| 独立 Chat 在线频道与故障隔离 | [阶段 5 规格与 C1–C5 拆分](docs/specs/2026-10-23-chat-reference-loop.md)（[#175](https://github.com/lvivvde/RealmMesh/issues/175)）；C1–C4 已实现协议、独立排序者、Realm/参考客户端闭环及双Scene/双Chat隔离；C5（#180）补齐 Chat/Realm SIGKILL、链路与回执丢失、旧资格、队列/截止、生产 1MiB mTLS 慢端和参考客户端通知溢出矩阵，并提供冻结源码/配置、实际指标、原始日志、归档 SHA256 的统一入口。阶段最终通过仍以双平台 CI 与各三轮归档为准。 |

旧 `Login → Realm 选角 → Gateway 入场` 链路已整体退役：`login` 服务身份、7000 端口与
旧入场消息编号都已删除，线名 `login` 永不复用（见[架构文档](docs/architecture.md)）。
启用新链路不需要任何开关，仓库里就只有这一条链路。

Scene S1–S5 本机多进程验收（隔离 etcd/MongoDB、自动生成测试服务身份）：

```bash
./scripts/run-scene-acceptance.sh --preset dev --jobs 6
```

报告保存在所选构建目录的 `acceptance/scene-reference-loop/`。独立 Scene 配置与参考客户端
接口见 [Scene 运行说明](docs/operations/scene-reference-loop.md)。默认登录开发拓扑仍可单独运行；
Scene 按需启用，缺失时不阻断 Realm 的心跳与训练。

Chat C1–C5 本机多进程统一验收（沿用所选 preset 的实际 binaryDir 和构建预算）：

```bash
./scripts/run-chat-acceptance.sh --preset dev --jobs 6
```

每次运行在所选构建目录的 `acceptance/chat-reference-loop/` 下保留报告、原始证据和归档。
报告逐例核对 CTest 发现清单、JUnit 与 GTest 原文，并按用例和服务实例检查日志及应采集的
HTTP 指标。报告列出 Chat 按结果和 Realm 按发送操作核验的延迟次数与总耗时。
缺项、重复、跳过、失败或运行中源码与配置变化均返回非零。
下载后在归档所在目录执行 `shasum -a 256 -c <运行编号>.tar.gz.sha256` 即可校验。
macOS/Linux CI 还会将报告、归档及校验文件持久上传为
`chat-c1-c5-<OS>-<run>-<attempt>` artifact；configure 失败也会先写入已登记 binaryDir，
未有登记时退到 `.local/acceptance/chat-reference-loop/`，不会只留临时日志。

## 必做路线图

按单人、逐步可验收的节奏推进。每阶段完成前保留“规划中”状态；实现状态以代码、
测试和可重复运行的验收记录为准。详细步骤见[接入与参考业务路线图](docs/plans/2026-09-27-login-chain-roadmap.md)，
当前与目标拓扑见[架构文档](docs/architecture.md)。

| 顺序 | 必做交付 | 完成标准 |
|---|---|---|
| 0 | 收束 Admission Grant 迁移 | 当前源码重新构建、测试；凭据不可互换、重复消费和存储故障均有证据；文档与现行协议一致。 |
| 1 | macOS 本机四服务登录闭环 | 可控数据桩下完成取号、放行、Gateway Handoff、Realm 入场、心跳和断开；Queue 重启保号，故障与恢复可重复验收。 |
| 2 | Linux 登录链接入可靠性与 M1–M4 | 验证 QUIC/TLS、跨进程和跨机器的接入链、故障恢复及分级负载；各级结果有环境、配置和指标报告。 |
| 3 | 真实账号与角色数据 | 账号与角色有真实持久来源；完成角色列表、创建、选择和归属校验，重启后可恢复；数据故障有明确反馈。 |
| 4 | 多实例 Scene 参考业务 | 客户端保持 Realm 长连接，Realm 将业务指令路由到独立 Scene 实例；两个玩家移动可互相看到，跨实例转场可随回执取得目标分片快照；实例动态加入、排空，故障隔离后可重新入场并恢复已确认的角色落点。 |
| 5 | 独立 Chat 服务 | 场景内和跨场景频道可在线收发；同频道消息顺序与失败反馈有验收；Chat 故障不阻断场景业务。 |
| 6 | 云端百万登录 M5 | 单独测量百万级瞬时登录的放行、位次、故障恢复和最终 Realm 连接容量；不以此宣称百万玩家移动或聊天容量。 |

**服务与部署边界：** 已接线的 `login_verify`、`queue`、`gateway`、`realm`，以及已接入的 `scene`、`chat`、`friend`，都应能以独立服务身份、独立进程部署和扩容；开发时允许同机合并运行。
`gateway` 只承载登录管线，业务消息由客户端直连 `realm` 后转交 Scene 或 Chat。
同一种 `scene` 服务可以有多个实例，各自承载场景分片；地图或房间不各占一个服务身份。
账号、角色与已确认场景落点由相应业务边界持久化，并复用存储接口，不预设通用
`storage` 服务或具体数据库产品。新增 Scene/Chat 业务链的必做验收范围是**本机多进程**；
Linux 跨机器 M1–M4 针对登录链接入，二者的验收结论分别记录。

**候选方向，尚非必做：** 邮件、FPS 大厅/匹配/房间，以及聊天历史和离线补投。
新增独立服务身份应有独立扩缩容、状态归属或故障隔离的真实需求；不为候选功能预建目录或
注册服务身份。

## 传输与安全

QUIC 与 TLS/TCP 使用相同证书、SNI 和 ALPN `realmmesh-edge/1`。两条路径都只接受
TLS 1.3；首版关闭 0-RTT、会话恢复、QUIC Datagram 与 keepalive。QUIC 每条连接只允许
一个客户端发起的长期双向流，允许连接地址迁移。

HTTP 服务边（健全服、排队服）复用同一证书与 reactor，ALPN 为 `http/1.1`，走自研的
有界 HTTP/1.1 编解码与最小服务端（[ADR-0007](docs/adr/0007-self-built-minimal-http1-stack.md)），
不引入第三方服务端库。

客户端建连策略由 `PreferredTransportConnector` 表达：QUIC 在 0ms 开始，TLS/TCP 在
350ms 后参与竞速，单次握手上限 3 秒、整轮上限 5 秒，第一个安全握手成功者胜出。
只有 `Unsupported`、`NetworkUnreachable`、`HandshakeTimeout` 可以触发降级；证书、
ALPN、鉴权或协议错误不会。网络不可达结果按当前网络缓存 5 分钟，网络切换时清除。
竞速在连网关与直连业务服两条连接上彼此独立适用。

当前仓库包含可移植的竞速策略与错误分类参考实现，首个客户端集成目标为 Windows；
生产客户端 SDK 不在本阶段范围内。

## 凭据体系

| 凭据 | 格式 | 签发方 | 消费方 | 有效期 | 单次消费 |
|---|---|---|---|---|---|
| 身份 Token | JWT/EdDSA（`iss=realmmesh/login-verify`） | 健全服 | 边缘验签、排队服、网关 | 30 min | 是（经 Admission Grant 按 `jti` 至多一次） |
| 排队号牌 | JWT/EdDSA（`iss=realmmesh/queue`，`aud=realmmesh-queue`、`purpose=queue-position`，含号值与 `identity_jti`） | 排队服 | 排队服查号、客户端轮询与找回 | ≤ 身份 Token 到期（`queued_number_ttl` 默认 1 h） | 否（位次查询复用） |
| Admission Grant | JWT/EdDSA（`iss=realmmesh/queue`，`aud=realmmesh-gateway`、`purpose=gateway-admission`，绑定 `identity_jti`、来源号值与 `deployment_id`） | 排队服 | 网关校验与集群消费 | 放行批次起算（`admit_grace` 默认 5 min，协议上限 10 min），且 ≤ 身份 Token 到期 | 是（同一 `identity_jti` 在一个 deployment 内至多一次） |
| EnterRealm 票据 | SessionTicket（对称键，用途字节 `EnterRealm=3`；旧用途字节作废不复用） | 网关 | 业务服 Realm 兑换 | 60 s | 是（重放防护） |

身份 Token 公钥经 `GET /.well-known/jwks.json` 发布。ADR-0004 要求私钥只在 Login Verifier，
并以 `kid` + JWKS 支持 24h 重叠轮换；当前装配仍有差距：Login Verifier、Queue Scheduler
与 Gateway 都读取 `REALMMESH_IDENTITY_KEY_SEED`（hex）构造身份 Token codec，
内部消费方尚未切换为仅持公钥的装配，不能把上述密钥隔离与轮换要求视为已交付。
封禁/白名单状态不入 Token（签发时检查 + 网关拉取时二次校验兜底）。

## HTTPS API

JSON over HTTP/1.1，keep-alive 必开：

| 端点 | 服务 | 请求 | 成功响应 |
|---|---|---|---|
| `POST /v1/login/verify` | 健全服 | `{account, credential}` | `200 {identity_token, account_id, expires_in}` |
| `POST /v1/queue/tickets` | 排队服 | Bearer 身份 Token | `202 {queue_number_token, number, estimated_wait_seconds}`。同一未过期 `identity_jti` 幂等。满额、等待超时或存储无法确认时返回 `503/2002` 和 `Retry-After: 1`，客户端沿用原身份重试 |
| `GET /v1/queue/progress` | 排队服 | — | `200 {released_number, admit_rate, server_time}`；可 CDN 缓存，位次/ETA 客户端本地算 |
| `GET /v1/queue/tickets/me` | 排队服 | Bearer 号牌 | `200 {status, position, estimated_wait_seconds}`；放行时 `status="admitted"` 并附 `admit_grant {admission_grant, number, expires_in}` |
| `GET /.well-known/jwks.json` | 健全服 | — | JWKS |
| `/healthz` | 两个服务 | — | 健康检查 |

HTTP 错误体为 `{code, message, retry_after_seconds?}`。凭据段 `1xxx` 包括 `1001` 凭据无效、`1002` 封禁、`1003` 白名单外、`1004` 玩家数据源暂不可用和 `1005` 验签工作者满额，后两者均为 HTTP `503`。
排队段 `2xxx` 包括 `2001` 号牌无效或过期和 `2002` 发号暂不可用。收到 HTTP `503`、`2002` 和有效的 `Retry-After` 时，参考客户端在原登录窗口内用同一身份重试。

网关的 `EdgeError.code` 包括 `1001` 凭据无效、
`1004` 满额拒绝 attach、`1005` 准入处理中（可重试）、`1006` 准入存储不可用（可重试）、`1007` 账号不具备准入资格（终止登录）、
`1008` 玩家数据暂不可用（退避后重新登录）、
`2002` 未认证、`3002` 入场票据无效，以及限流时的 `429`（带 `retry_after_seconds`）。
这两套 code 与 `Envelope.message_id` 是三个独立编号空间，数值相同不代表同一含义。各服务
在独立 metrics 端口暴露 Prometheus 指标（见“运行”）。

## 网关登录管线

`GatewayLoginPipeline` 是 Edge Session 登录阶段、准入额度、账号拉取结算、Handoff、
会话收尾与对应指标的唯一权威。`GatewayFrame` 每帧只解析当前 Realm 端点并调用一次
`advance()`；传输事件与命令分别经 `EdgeRuntimePrimaryTransport` 适配，账号拉取经
有界异步 `PlayerDataAccountFetchPort` 适配；`DelayedAccountFetchPort` 仅用于未配置数据源的隔离测试。旧的分步编排与公开 helper 已删除，不存在双路径。

```mermaid
stateDiagram-v2
    [*] --> Pending: 握手成功
    Pending --> Fetching: 身份 Token + Admission Grant 验讫（按 identity_jti 集群单次消费）
    Pending --> Closed: 凭据无效 / 额度外拒绝
    Fetching --> HandedOff: 拉取完成，签发 EnterRealm + 端点下发
    Fetching --> Closed: 重试耗尽（归还连接与拉取额度）
    HandedOff --> Closed: 短宽限收尾（客户端已直连业务服）
    Closed --> [*]
```

`pending → fetching` 的三重闸是身份 Token → Admission Grant → 集群消费提交，全部
通过才迁移并占用拉取额度；额度探针先于消费提交，满额拒绝不烧凭据，准入存储不可用
只返回可重试结果。拉取按全局预算池限流，指数退避 ≤3 次 × 2s，失败断开并归还连接额度
与拉取预算。协议上网关以 `EdgeAttach`（1301/1302）接收凭据、以 `EnterRealmGranted`
（1303）下发直连凭证与业务服端点。

MsQuic 回调、TLS/epoll 事件被适配为统一 `EdgeEvent`，再进入有界入站队列；帧线程
只消费事件并提交有界出站命令。过载时可靠连接会被关闭，不允许无界增长。

## 服务发现与额度

服务发现默认关闭，此时使用 Lua 中的固定下游地址。开启后，服务在运行时监听器就绪后
通过 etcd v3 Lease 发布端点并 Watch 下游；首次注册成功才进入 ready。`required = true`
会将注册失败显式报错，`false` 会记录告警并保持 not-ready，统一启动器不放行未就绪的
服务。

网关与业务服同时按阈值向 etcd 上报实例额度：key 为
`/realmmesh/budgets/service/<gateway|realm>/<instance_id>/budget`，值
`{conn_free, fetch_free?, updated_at}`（`fetch_free` 只在有拉取管线的 `gateway` 上出现，
`realm` 的 `has_fetch = false`），与实例注册挂同一租约（实例死则额度消失）。排队调度服
Watch 该前缀，按 `min(Σ网关 fetch_free/conn_free, Σ业务服 conn_free, 配置步长)` 定时放批
（≥2s 一批）。

## 构建

三平台支持等级见 [ADR-0002](docs/adr/0002-cross-platform-support-policy.md) 与
[ADR-0012](docs/adr/0012-macos-local-quic.md)：Linux 是生产与行为基准（缺失 MsQuic
即配置失败，CI 的 QUIC 回归在此），macOS 是开发基准（编译、起拓扑、`ctest` 全绿；
装了 Homebrew `libmsquic` 即在本地编入并测试 QUIC，未装则 `TransportFactory` 按平台
能力禁用 QUIC，只走 TLS/TCP），Windows 当前只交付后端开关（`iocp` 可配置但显式未实现，不进 CI）。同一构建只编入一个平台后端，
后端在配置期选定（[ADR-0001](docs/adr/0001-compile-time-platform-backends.md)）。

构建需要 CMake 3.20+ 与配套的 CTest、C++20 编译器、Make、Python 3、OpenSSL 3 开发包和
`openssl` 命令。默认预设 `dev` 使用 Ninja 1.11+。没有 Ninja 时可用
`./scripts/test-fast.sh --preset dev-make` 构建并运行 Unit。
**全量测试仍需要 PATH 中的 Ninja 1.11+**，因为构建契约用例会单独配置 Ninja 工程，
即使主工程用了 `dev-make` 也一样。

以下全量步骤都在仓库根目录执行。用 Node.js 和 npm 在配置前装好网页依赖，才能注册
双人 WebSocket 用例。etcd、`mongod` 和 `mongosh` 仅需准备二进制，测试夹具自行启停
隔离实例。其他第三方源码随工程构建。

Ubuntu 24.04（生产基准，含 QUIC）：

```bash
sudo apt install build-essential cmake curl ca-certificates python3 openssl libssl-dev libnuma1 ninja-build nodejs npm
./scripts/install-msquic-dev.sh
./scripts/install-etcd.sh
./scripts/install-mongodb.sh
npm ci --prefix tools/browser-demo
./scripts/build.sh
```

### 无 sudo 的 Ubuntu 24.04

在 Linux 或 WSL2 的 Ubuntu 内使用原生 x86_64 或 ARM64 工具。以下步骤假定已有
GCC/G++、Make、Python 3、curl、CA 证书、可用的 APT 索引和 `dpkg-deb`。
若缺 CMake 或 Node.js，把对应架构的官方二进制发行包分别解到 Git 忽略的
`.tools/cmake/` 和 `.tools/node/`，使各自的 `bin/` 下有 `cmake`、`ctest` 和 `node`、`npm`。
以下命令把 Ninja、OpenSSL 和 libnuma 解到仓库内，保留 Ubuntu 的多架构目录。

```bash
mkdir -p .tools/sysroot .tools/debs
(
    set -e
    cd .tools/debs
    apt-get download ninja-build openssl libssl-dev libssl3t64 libnuma1
    for package in ./*.deb; do dpkg-deb -x "$package" ../sysroot; done
)
```

每次打开新终端，在仓库根目录设置环境。GCC 给出的目录名通常是 `x86_64-linux-gnu`
或 `aarch64-linux-gnu`。显式指定 OpenSSL 前缀后，CMake 同时使用该前缀下的通用头、
架构专用头以及对应的 `libssl` 和 `libcrypto`。

```bash
arch="$(gcc -print-multiarch)"
export OPENSSL_ROOT_DIR="$PWD/.tools/sysroot/usr"
export PATH="$PWD/.tools/cmake/bin:$PWD/.tools/node/bin:$OPENSSL_ROOT_DIR/bin:$PATH"
export OPENSSL_CONF="$PWD/.tools/sysroot/etc/ssl/openssl.cnf"
export CMAKE_LIBRARY_PATH="$OPENSSL_ROOT_DIR/lib/$arch${CMAKE_LIBRARY_PATH:+:$CMAKE_LIBRARY_PATH}"
export LD_LIBRARY_PATH="$OPENSSL_ROOT_DIR/lib/$arch${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
```

首次构建前运行三个安装脚本。它们把固定版本的 MsQuic、etcd、MongoDB 和 mongosh
装到 `.tools/`，均无需 sudo。安装网页依赖后执行全量构建。

```bash
./scripts/install-msquic-dev.sh
./scripts/install-etcd.sh
./scripts/install-mongodb.sh
npm ci --prefix tools/browser-demo
./scripts/build.sh --preset dev-make
```

核对配置输出中的 `RealmMesh: OpenSSL` 指向 `.tools/sysroot/usr`，且出现
`realm_network: QUIC transport enabled`。从系统库切换过来时，按下方的缓存迁移提示
清理旧发现结果，必要时另加 `-UMSQUIC_NUMA_LIBRARY`。
`CMAKE_LIBRARY_PATH` 环境变量用冒号分隔，作为 CMake `-D` 参数时用分号分隔并给整个参数加引号。
非系统目录中的 MsQuic 和 libnuma 会写入可执行文件的 RUNPATH。RUNPATH 不传递，
保留 `LD_LIBRARY_PATH` 以便加载间接依赖。用 `ldd build/dev-make/bin/realm_mesh`
检查实际库路径和 `not found` 项。

### macOS

开发基准使用 Homebrew。安装 `libmsquic` 即本地启用 QUIC，省去它时只走 TLS/TCP。

```bash
brew install cmake openssl@3 ninja libmsquic node
export PATH="$(brew --prefix openssl@3)/bin:$PATH"
./scripts/install-etcd.sh
brew tap mongodb/brew && brew trust mongodb/brew && brew install mongodb-community mongosh
npm ci --prefix tools/browser-demo
./scripts/build.sh
```

### 第三方来源与配置状态

配置开头由 `cmake/RealmMeshOpenSSL.cmake` 统一选定并校验 OpenSSL，Mongo 驱动与网络层都复用这一份结果；
配置输出的 `RealmMesh: OpenSSL` 行给出版本、安装前缀与 root 来源。

- **OpenSSL**：显式 `OPENSSL_ROOT_DIR`（`-D` 或环境变量）优先，无效即失败、不回退；未指定时
  macOS 默认 Homebrew `openssl@3` 专用前缀。不能用共享前缀 `/opt/homebrew/include`：其中还有
  Homebrew 的 Abseil（`mongodb-community` 会顺带装上），会盖过工程固定版本。Linux 未指定时交给 FindOpenSSL 的系统搜索（`libssl-dev`）。配置期会校验：头文件来自专用
  include 目录，头与库属于同一安装，探针程序能链接（架构一致），头与运行时主次版本一致。
- **protoc**：默认下载并校验官方 protoc 35.0（无官方包的宿主从源码构建）。要用本机已有的 protoc，唯一入口是
  `-DREALMMESH_PROTOC_EXECUTABLE=<绝对路径>`，版本必须是 35.0，无效即失败、不改走下载。
  `WITH_PROTOC` 只是内部映射，不接受外部设置。
- **Mongo 驱动版本**：C 驱动 2.5.5 与 C++ 驱动 4.6.0 在 `third_party/mongo` 各自设定，通用键
  `BUILD_VERSION` 不进缓存，避免重新配置后改写版本头、触发大批重编。

Mongo、protobuf 等 FetchContent 依赖按固定 URL + SHA256 获取；`FETCHCONTENT_SOURCE_DIR_<NAME>` 只作显式的
开发/实验覆盖（如复用已下载并核对过的源码），不属于验收构建的默认来源。

旧构建目录里残留的冲突缓存会让配置明确失败，错误信息列出缓存项与迁移命令，按提示定向移除即可，无需删构建目录：

| 残留 | 迁移 |
| --- | --- |
| 旧版配置留下的 `BUILD_VERSION`，或手动 `-DBUILD_VERSION` | `cmake --preset dev -UBUILD_VERSION` |
| `OPENSSL_INCLUDE_DIR` 等发现结果不在选定 root 内（如 `/opt/homebrew/include`） | `cmake --preset dev -UOPENSSL_INCLUDE_DIR`（报错列出的其他键同理） |
| `-DWITH_PROTOC=...` | `cmake --preset dev -UWITH_PROTOC -DREALMMESH_PROTOC_EXECUTABLE=<路径>` |

本机路径（OpenSSL、protoc、MsQuic 前缀等）不写进仓库预设：复制
[`CMakeUserPresets.example.json`](CMakeUserPresets.example.json) 为 `CMakeUserPresets.json`（已被
`.gitignore` 忽略），改成本机路径并删去不需要的键；它以 `dev-local` 继承 `dev`，构建目录为 `build/dev-local`，
用 `cmake --preset dev-local`、`cmake --build --preset dev-local`、`ctest --preset dev-local` 配置、构建、测试。
`dev` 改用 Ninja 后，继承它的 `dev-local` 也随之是 Ninja：`build/dev-local` 里若还留着 Make 生成的缓存，
CMake 会拒绝换生成器，删掉该目录后重新配置即可；想在本机预设上继续用 Make，就让它改为继承 `dev-make`。

仓库预设：`dev`（Ninja，`build/dev-ninja`，日常默认）与 `dev-make`（Unix Makefiles，`build/dev-make`，
Make 回退）。两者都继承隐藏的 `realmmesh-base`，后者把缓存变量 `REALMMESH_PRESET` 设为当前预设名；派生的
用户预设继承 `dev` 时同样得到自己的名字。`dev` 要求 Ninja 1.11+（`ninja -t missingdeps` 的最低版本）：
缺失或过旧时配置在 `project()` 之前停下，提示安装或显式改用 `--preset dev-make`，从不悄悄换生成器。
Ninja 下库与生产程序的链接进深度 1 的原生池，编译仍用满 `--jobs`；GTest 可执行文件不进池（链接边里带着用例
发现，见[实施记录](docs/research/build-tool-cache-decisions.md#实施记录123)）；libsodium 照旧是单独的 `make -j1`。旧的 `build/dev`
（`dev` 曾用 Make 时的目录）不会被删除、搬移或换生成器，确认不再需要后自行删除即可。

原生 C/C++ 编译缓存（#124）：`REALMMESH_CCACHE` 缺省 `AUTO`，PATH 有 ccache 4.x（≥4.8）即启用，缺失时打印关闭；`ON` 缺工具或显式工具路径无效会配置失败。Ubuntu 可 `sudo apt install ccache`，macOS 可 `brew install ccache`，入口不自动安装。`cmake --preset dev -DREALMMESH_CCACHE=OFF` 关闭并移除项目管理的 launcher，之后 `./scripts/build.sh` 保持该缓存选择；`AUTO` 可重新开启。已有自定义 compiler launcher 与开启缓存冲突时明确报错，OFF 保留用户 launcher。

专用缓存缺省 `${sourceDir}/.cache/ccache`（在 build 外，git 忽略），上限 5GiB；构建目录清理不会删除它。用户预设可覆盖 `REALMMESH_CCACHE_DIR`（绝对路径）、`REALMMESH_CCACHE_MAX_SIZE` 和 `REALMMESH_CCACHE_EXECUTABLE`。配置隔离个人/系统 ccache 设置并在每次调用固定 content 编译器校验、空 sloppiness、调试目录哈希、系统头检查、压缩及禁止硬链接；不强设路径映射，也不缓存 libsodium 的外部 Make 编译。`CCACHE_DIR=<专用目录> ccache --show-stats --verbose` 查看命中/未命中/大小/淘汰，未命中正常源码编译，编译错误不重试。

CI 两平台显式 ON，专用目录上限 2GiB，仅恢复 ccache 对象。兼容键包括 OS/架构、编译器内容/版本/目标、SDK/sysroot/标准库宏、工具版本、Debug 配置、固定依赖元数据及补丁；每桶每周最多发布一个不可变快照。PR 只恢复，成功完成全部验证的 main push 或 main 手动维护运行才发布；恢复/保存失败允许继续，统计和传输秒数留在日志。实际收益与尚未覆盖的 CI 运行见[阶段报告](docs/research/build-optimization-results.md)。

配置时 `cmake/RealmMeshBuildDirInfo.cmake` 记下「预设 → 真实构建目录」：`build/.build-dirs/<预设>.txt`
是登记，`<构建目录>/realmmesh-build-dir.txt` 是该目录自带的身份。脚本入口都接受 `--preset NAME`
（默认 `dev`），按这份记录找构建目录，不自行解析预设 JSON；预设未配置、登记与目录身份不符或目录来自另一
棵源码树时直接失败并提示配置命令。`./scripts/build-dir.sh --preset NAME` 输出该预设已配置的构建目录。

源码路径经过符号链接时，首次手动配置前用 `cd -P .` 切到物理路径。后续也从同一路径配置。
`test-fast.sh` 与 `build.sh` 都使用物理路径。在同一个 Ninja 构建目录中交替使用链接路径和物理路径，
可能让同一个依赖目标出现两种路径写法，触发额外编译。

`scripts/build.sh [--preset NAME] [--jobs N]` 用同一个预设依次执行 `cmake --preset`、`cmake --build --preset` 和
`ctest --preset -j 1`（配置 + 构建 ALL + 串行全量测试），并把仓库根的 `compile_commands.json` 符号链接指向所选
预设的编译数据库；切换预设时改指向，仓库根若是普通文件则保留并告警。只有 `build.sh` 与 `test-fast.sh` 会刷新这个链接：
单独执行 `cmake --preset dev` 不改它，切到 Ninja 后它仍指向旧目录（如 `build/dev`），跑一次上述脚本即可改指向。

Linux 的 MsQuic 开发安装脚本固定使用 Microsoft 官方 `libmsquic 2.6.1` 包和对应头文件，
下载内容均校验 SHA-256；macOS 用 Homebrew 当前的 `libmsquic` 2.6.x。CMake 输出会打印
找到的 MsQuic 版本，次版本偏离 2.6 时告警。也可自行安装 MsQuic，并通过 `MSQUIC_ROOT`
指向其前缀。
Linux 安装脚本支持 x86_64 与 ARM64（aarch64），按宿主架构选择 MsQuic、etcd、
MongoDB 与 mongosh 的固定版本及校验和；MsQuic 和 MongoDB 使用 Ubuntu 24.04
上游构建。CMake 在 Linux ARM64 上也下载并校验官方 protoc 35.0，避免进入
Protobuf 编译器源码的 bootstrap 构建路径。ARM64 开发环境也必须编入 QUIC，配置输出应包含
`realm_network: QUIC transport enabled`。Linux CI 仍以 Ubuntu 24.04 x86_64 为门槛；
其他发行版版本与 ARM64 的兼容性须由本机实际构建和测试确认。
Ubuntu 26.04 ARM64 的本机步骤与测试边界见[Linux ARM64 开发环境](docs/operations/linux-arm64-development.md)。
服务发现需要本地 etcd：`./scripts/install-etcd.sh` 安装固定版本 3.6.14，
`./scripts/run-etcd-dev.sh` 以前台单节点启动。

玩家数据存放在 MongoDB 副本集（[ADR-0011](docs/adr/0011-mongodb-authoritative-player-data.md)）。
手动开发联调（macOS 与 Linux 都一样）直连远程共享开发库，开发机不需要安装或运行
MongoDB 服务：`./scripts/configure-shared-mongodb.sh vps` 取一次私有连接材料，之后用
`./scripts/with-shared-mongodb.sh <命令>` 启动服务，详见[共享库说明](docs/operations/shared-mongodb.md)。

自动化集成测试不连共享库，而是由夹具在本机拉起临时 `mongod`，所以跑全量测试的机器
需要 MongoDB 二进制：Linux（CI 自动执行）用 `./scripts/install-mongodb.sh` 下载固定版本到 `.tools/`；
macOS 用 `brew tap mongodb/brew && brew trust mongodb/brew && brew install mongodb-community mongosh`。
离线时可用 `./scripts/run-mongodb-dev.sh` 在 `127.0.0.1:27017` 前台启动本机单节点 `rs0`
（数据在 `.runtime/mongodb`，不碰系统或 Homebrew 的 MongoDB 服务的配置与数据目录；两者都占 27017，
同时只能运行一个），此时不经包装命令，配置回落到默认本机 URI。

## 开发证书与密钥

私钥不得提交仓库。下面示例生成仅用于本机的短期证书；生产环境应由受信 CA 签发，
客户端必须进行 DNS 名称和证书链校验。健全服与排队服还需各自的 Ed25519 签名种子
（hex），网关另需 Admission Grant 验签公钥与消费记录摘要键：

```bash
mkdir -p .local/tls
openssl req -x509 -newkey rsa:2048 -nodes \
  -keyout .local/tls/private-key.pem \
  -out .local/tls/certificate.pem \
  -days 7 -subj /CN=localhost \
  -addext 'subjectAltName=DNS:localhost,IP:127.0.0.1'

export REALMMESH_TLS_CERTIFICATE_FILE="$PWD/.local/tls/certificate.pem"
export REALMMESH_TLS_PRIVATE_KEY_FILE="$PWD/.local/tls/private-key.pem"
export REALMMESH_SESSION_TICKET_KEY="$(openssl rand -hex 32)"   # 网关签发 / Realm 兑换
export REALMMESH_IDENTITY_KEY_SEED="$(openssl rand -hex 32)"   # 健全服签发身份 Token
export REALMMESH_QUEUE_NUMBER_KEY_SEED="$(openssl rand -hex 32)"      # 排队服签发排队号牌
export REALMMESH_ADMISSION_GRANT_KEY_SEED="$(openssl rand -hex 32)"   # 排队服签发 Admission Grant
export REALMMESH_ADMISSION_GRANT_PUBLIC_KEY="<与上一行种子配对的 Ed25519 公钥 hex>"  # 网关验签
export REALMMESH_ADMISSION_CONSUMPTION_DIGEST_KEY="$(openssl rand -hex 32)"  # 网关消费记录摘要键
```

网关只持 Admission Grant 公钥，私钥仅存在于排队服；仓库目前没有从种子导出公钥的脚本，
公钥由部署方的密钥流程提供。集群消费记录用摘要键派生稳定的 `grant` 摘要，不保存原始凭据。

统一入口当前会忽略 `SIGHUP`，证书与私钥只在进程启动时加载。轮换开发或生产凭据后，
需要重启对应进程。

## 运行

先完成构建、etcd、开发证书与签名材料准备，并按[共享库说明](docs/operations/shared-mongodb.md)配置数据库连接。
管理脚本的启动范围不同：all-in-one 运行默认四服务拓扑；dev-services 只管理 Realm 与 Gateway，
完整登录还需另行启动 Login Verifier 与 Queue Scheduler。

```bash
# all-in-one：单进程承载完整拓扑（四个服务）
./scripts/with-shared-mongodb.sh ./scripts/dev-all-in-one.sh restart
./scripts/dev-all-in-one.sh status
./scripts/dev-all-in-one.sh stop

# 同机多进程开发模式：realm 与 gateway 各占一个进程
./scripts/with-shared-mongodb.sh ./scripts/dev-services.sh restart
./scripts/dev-services.sh status
./scripts/dev-services.sh stop

# 用另一个预设的构建产物启动（默认 dev）
./scripts/with-shared-mongodb.sh ./scripts/dev-services.sh --preset dev-make restart
```

脚本默认使用 `.runtime/tls/` 中的开发证书，将 PID 写入 `.runtime/pids/`。all-in-one
控制台输出追加到 `.runtime/logs/all-in-one/console.log`；多进程模式的 supervisor
日志写入 `.runtime/logs/supervisor/console.log`，各服务输出追加到
`.runtime/logs/<service>/console.log`。首次运行前需要完成构建和开发证书生成。
启动时按 `--preset`（默认 `dev`）取已配置构建目录中的 `realm_mesh`（macOS 上连同
`realm_detach`）；`stop` / `status` 只看 PID 文件，不需要构建目录。

多进程脚本由后台 supervisor 按 `Realm → Gateway` 启动，每个服务的
`realmmesh_service_ready` 指标变为 `1` 后才启动下一个服务。默认每项最多等待
10 秒，可用 `REALMMESH_STARTUP_TIMEOUT_SECONDS` 调整。任一服务启动失败或运行中
退出时，supervisor 会按 `Gateway → Realm` 回收整组进程。
Supervisor 管理进程在 `wait` 边界接收停止信号，工作进程通过本地停止文件在安全点收尾；
管理进程回收工作进程后清理该文件，避免 Bash 5.2 的信号 trap 重入命令替换解析器。

这里的“多进程”只表示同一开发机上的独立服务进程，仍使用 Lua 中的环回地址，
不代表已经支持跨机器生产部署、服务多副本或高可用。

也可以手动启动。`realm_mesh` 是唯一入口，默认按 `configs/main.config` 的拓扑
all-in-one 启动全部服务（`dev` 预设的构建目录即 `build/dev-ninja`，其他预设用
`./scripts/build-dir.sh --preset NAME` 查）：

```bash
./scripts/with-shared-mongodb.sh ./build/dev-ninja/bin/realm_mesh --config configs
./scripts/with-shared-mongodb.sh ./build/dev-ninja/bin/realm_mesh --config configs --service login_verify   # 单服务模式
```

用法：`realm_mesh [--config <dir>] [--service <name>] [--instance-id <id>]
[--node-id <id>] [--zone <zone>] [--tick-rate <Hz>]`。`--config` 默认当前目录下的 `configs/`；
已注册的服务名为 `login_verify` / `queue` / `realm` / `gateway` / `scene` / `chat` / `friend`；默认拓扑只包含前四个。
Scene 需先加入自己的拓扑并配置独立 mTLS，见[运行说明](docs/operations/scene-reference-loop.md)。
`--service` 将所选拓扑收窄为单服务进程；`--instance-id` / `--node-id` / `--zone` 覆盖服务发现身份。`SIGINT` / `SIGTERM`
触发优雅停机。

`--tick-rate` 设置这个宿主进程每秒调度服务的次数，接受 1 到 1000 的整数，默认 20。浏览器试玩启动器为两个游戏宿主选用 60 Hz。

独立部署 Queue 时，可用 `--service queue --tick-rate 25` 对照默认 20 Hz。该参数影响整个宿主进程。[跨虚拟机三成员验收](docs/research/queue-vm-entry-2026-12-26.md#12-月-27-日跨虚拟机复测)使用 160 并发、每号新建 TLS 连接，每轮确认 122880 个新号。12 月 27 日首套完整矩阵中，三成员 25 Hz 的 Release 和 Debug 均逐轮达到 1700 号/秒，三成员 20 Hz 均低于目标。同一套 Release 程序独立再测时，主组一轮仅 1540.79 号/秒，整组未通过。四台虚拟机共用物理宿主，实际放行和入场另行计量。

发号、放行、实际入场分别计数。Queue 默认每两秒最多放行 3000 人，单个默认 Gateway 最多提供 1000 个拉取名额，实际额度还受在途请求和 Realm 剩余连接数限制。按[多副本验收](docs/operations/queue-replica-acceptance.md)核对存储复制，按[实际入场压测](docs/operations/login-entry-acceptance.md)核对最终进入 Realm 并完成心跳的账号数。

运行 `python3 scripts/run-queue-replica-acceptance.py --profile smoke` 可验证三个独立投票成员的复制、选主、故障拒绝和冷备重启。容量矩阵和故障判定见[操作说明](docs/operations/queue-replica-acceptance.md)。Queue 仍只配置一个 `etcd_endpoint`，该端点故障时，即使其他成员可写，仍须停止原 Queue，确认新端点属于同一集群后再启动冷备。

默认监听：

| 服务 | 端口 | 传输 | metrics |
|---|---|---|---|
| `login_verify` | 0（内核分配） | HTTPS/JSON | 9104 |
| `queue` | 0（内核分配） | HTTPS/JSON | 9105 |
| `gateway` | 8000 | QUIC 优先，TLS/TCP 兜底 | 9103 |
| `realm` | 7100 | TLS/TCP | 9102 |
| `scene`（按需启用） | 7200 | 内部 TLS/TCP，双向服务身份校验 | 9106 |
| `friend`（独立拓扑） | 7400 | 内部 TLS/TCP，双向服务身份校验 | 9108 |
| `chat`（按需启用） | 7300 | 内部 TLS/TCP，双向服务身份校验 | 9107 |

健全服与排队服在开发配置里以 `listen_port = 0` 由内核分配端口（避免端口冲突），
部署时显式指定。Gateway 会把两个候选端点一并下发，候选项包含
`protocol/address/port/priority`；QUIC 与 TLS/TCP 使用相同主机名和数字端口（分别占用
UDP 与 TCP 端口空间）。

玩家端沿用已选角的 Realm Session，[浏览器演示](docs/operations/browser-demo.md#管理好友)自动启用好友入口。常规部署默认关闭。启用时按以下步骤配置。

1. 为 Realm 和好友服务启用同一集群的[服务发现](configs/common/discovery.lua)，确认共用玩家数据源。
2. 将 [realm.lua](configs/services/realm.lua) 顶部的 `enable_friends` 设为 `true`，在 `realm.friends.server_identities` 中逐个登记实例编号与证书上的精确 DNS SAN。设置 `REALMMESH_SERVICE_CA_FILE`、`REALMMESH_REALM_CERTIFICATE_FILE` 和 `REALMMESH_REALM_PRIVATE_KEY_FILE`。模板会把 Realm 载荷上限调到 32768 字节，自定义配置还须保证每个已启用监听的待发送缓冲至少有 32772 字节。
3. 为好友服务设置 `REALMMESH_SERVICE_CA_FILE`、`REALMMESH_FRIEND_CERTIFICATE_FILE` 和 `REALMMESH_FRIEND_PRIVATE_KEY_FILE`。默认授权 DNS SAN 为 `realm-dev-01.realm.service` 的调用者代表 Realm 1。在选角后使用[好友玩家协议](docs/protocol.md#好友玩家协议)。

启用好友通知时，先升级能识别 `Entry.presence` 的调用端，再升级同一集群所有好友实例和 Realm，最后让玩家端发送 `WATCH_UPDATES`。好友服务需要在原玩家数据库创建和读写 `friend_presence` 及其索引。各实例与 MongoDB 应保持时钟同步。旧名单中缺少的状态显示为未知。旧 Realm 尚未上报的角色无法据此判断真实在线情况。

选角后，即使玩家没有打开好友面板，Realm 也会续期该角色的在线状态。只有订阅者收到通知。断线后重新选角并订阅即可取回当前待处理数量，服务中断期间的变化会合并。详见[在线状态和申请通知](docs/specs/2026-11-07-friend-service.md#在线状态和申请通知)。

独立运行好友服务的开发进程经共享 MongoDB 包装脚本启动。

```bash
./scripts/with-shared-mongodb.sh ./build/dev-ninja/bin/realm_mesh --config deploy/friend --service friend
```

`deploy/friend` 自带单服务拓扑，共用 `configs/common` 和 `configs/services`。启用 `service_discovery.enabled` 后，宿主向配置的 etcd 发布 `friend` 实例及其 `friend_internal` 端点。每个实例使用独立的 `instance_id`，监听可达端口，通告可达的 IPv4 地址。所有实例共用同一个 MongoDB 副本集、数据库和容量配置。扩展调用方时，同时更新各实例的 `allowed_client_identities` 和 `friend.realm_ids`。每个允许的身份必须填写完整的 `.realm.service` 域下的 DNS SAN，映射到一个非零 Realm 编号。以点开头、包含通配符或空字符的身份会使启动失败。

在 [friend.lua](configs/services/friend.lua) 的 `friend` 表中，`max_friends` 控制好友名单，`max_requests` 控制收到的有效申请，`max_blocklist` 控制自己的好友黑名单。省略时分别取 200、100、200。每项只接受 1 至 256 的整数，越界时进程拒绝启动并报告配置键和范围。监听的 `max_pending_output_bytes` 默认为 131072 字节，须在 32772 至 1048576 字节之间。即使缩小名单容量，出站缓冲仍要装得下带 4 字节长度头的[完整名单](docs/protocol.md#好友服务内部-rpc)。若历史导入的角色名超过 64 个 UTF-8 字节，包含它的名单会返回 `UNAVAILABLE`，修复角色资料后可重新查询。

容量在启动时读取。调整时先排空并停止原有好友实例，再用相同的新配置启动全部实例。新旧配置混用时，每个实例按自己的上限接收写入。降低容量保留已有关系、有效申请和屏蔽记录，仍可完整查询、删除好友、拒绝申请和解除拉黑。某类名单达到或超过新上限时，新增返回 `LIST_FULL`，降到上限以下后可用新编号再试。

调用服务在工作线程共用 [FriendClient](game/common/include/realmmesh/game/common/friend_client.hpp)，传入持续维护订阅的 Service Registry、服务 CA、调用方证书链和私钥。`FriendClientOptions::server_identities` 逐项配置实例编号与服务端证书的精确 DNS SAN，例如将 `friend-dev-01` 映射到 `friend-dev-01.friend.service`。先在调用方登记新实例的身份，再启动新实例。etcd 只提供地址。调用方须先停止使用客户端、调用 `stop()`，再销毁注册表。故障时按[内部 RPC 契约](docs/protocol.md#好友服务内部-rpc)处理未知结果。[多实例验证](tests/README.md#好友服务)

同名重启前，须成功查询 etcd 并确认旧实例已注销或租约已过期。查询失败时继续等待。新进程可更换端口，调用方仍按该实例编号核对证书。若更换了证书上的 DNS SAN，须同步更新调用方的允许列表。短暂失去所有获准实例时，保留待确认修改的原编号和签发时间，待新快照到达后再确认。

启用好友黑名单前，先将调用端升级到能识别 `BLOCKED` 的版本，排空并停用全部旧好友服务实例，再由新实例接收拉黑请求。首次拉黑会升级该角色的名单格式，即使解除全部拉黑，旧实例也无法读取。回滚前须检查[存储兼容性](docs/architecture.md#friend-service)。

## 配置

启动配置位于 `configs/`，按 `common/` + `services/<name>.lua` 分层装载，拓扑由
`main.config` 描述。安全传输示例：

```lua
{
    name = "client_quic",
    protocol = "quic", -- 或 "tls_tcp"
    enabled = true,
    listen_address = "0.0.0.0",
    listen_port = 8000,
    max_sessions = 10000,
    max_payload_size = 65536,
    max_pending_output_bytes = 4194304,
    handshake_timeout_ms = 3000,
    idle_timeout_ms = 30000,
    alpn = "realmmesh-edge/1",
    certificate_chain_file_environment = "REALMMESH_TLS_CERTIFICATE_FILE",
    private_key_file_environment = "REALMMESH_TLS_PRIVATE_KEY_FILE",
}
```

健全服的账号有效性数据源是 `AccountStore`；生产配置由共享 MongoDB 玩家数据源实现（`configs/common/player_data.lua`），
`configs/common/accounts.lua` 只在空库首次启动时导入。Gateway 通过有界异步读取复核
账号准入事实；EnterRealm 票据只绑定账号与 Realm，兑换后进入选角阶段，
角色归属由 Realm 在选角时校验。已提交数据在进程重启后保留。
排队服的放行步长（`release_step`）与批次间隔（`release_interval_seconds`）、网关的
拉取并发预算（`pipeline_fetch_capacity`）、拉取工作线程（`fetch_workers`）、单次拉取超时
（`fetch_timeout_ms`）与重试参数、健全服的验签工作者（`verify_workers`）与在途上限
（`verify_capacity`）都在各自服务配置中。

## 测试

归置、注册与标签约定见 [tests/README.md](tests/README.md)。分类标签只有 `unit` 与
`integration` 两类：进程内单测与 Lua 模块测试归 `unit`（快速子集），占用固定端口
或拉起 `realm_mesh` 的用例必须显式标 `integration`；Lua 套件另带的 `lua` 标签只作
筛选（`ctest -L '^lua$'`）。

```bash
./scripts/test-fast.sh --list-targets  # 按当前预设查询可单独运行的 Unit 目标
./scripts/test-fast.sh        # 快速子集：配置 + 只构建 Unit 聚合目标 + 4 路跑 unit 用例
./scripts/test-fast.sh --target lua_runtime_test --test-regex Reload   # 聚焦一个 Unit 目标与部分用例
./scripts/test-watch.sh       # 保存即重跑快速入口（单跑一轮加 --once）
./scripts/build.sh            # 配置 + 构建 ALL + 全量测试（串行）
./scripts/build.sh --preset dev-local --jobs 4   # 换预设、指定编译并行
ctest --preset dev -j 1       # 只跑全量测试
ctest --preset dev -L '^lua$' # 只筛 Lua 用例（标签筛选是正则，要加锚点）
```

快速入口不是完整验证；退出码、编译并行预算（缺省按本机 CPU/内存与 cgroup 限额推算，如 8 GiB 机器 2 路、上限 8 路）与筛选规则见
[tests/README.md](tests/README.md#运行方式)。

单元测试基座是 Google Test 1.17 与 LuaUnit v3.5（均经 FetchContent 固定版本），
分别由 `realm_add_gtest` / `realm_add_lua_test` 注册；`configs/*.lua` 的真实加载路径
在 C++ 侧由 `configs_load_smoke_test` 覆盖，不在 Lua 里测。

集成测试覆盖真实 TLS 1.3/ALPN 往返、真实 MsQuic 往返（Linux，以及装了 `libmsquic` 的 macOS）、无 ALPN 不创建
业务连接、QUIC 竞速与安全降级分类、IPv6 双栈、端点序列化、Edge Session 三阶段管线
与凭据校验链（身份 Token 校验、Admission Grant 身份绑定与集群单次消费、EnterRealm
票据单次兑换），
以及完整的 Gateway 准入→直连票据→Realm 入场链路；同时覆盖 all-in-one 和同机多进程
启动、就绪门禁、失败整组回收与反序停机，以及已退役消息编号在 Realm 与 Gateway 两侧
被拒。prometheus 规则与 Grafana 仪表盘的指标引用由 `observability_artifacts_test`
守住，改动指标名而不更新规则会失败。

压测工具 `realm_mesh_loadgen`（#48）以真实服务回环驱动机器人，按阶段
（`--phase verify|tickets|poll|gateway|gateway_soak|full`，旧 `all` 是
`gateway_soak` 的 CLI 别名）与内置档（`--profile soak|m2`）跑定向压测。
所有目标与应用客户端共用 `game/client` 的 Login Chain。工具按验证、取号、轮询、
网关准入、Handoff、Realm 入场和心跳分别汇总指标。`full` 可使用
[连续账号区间、Realm Session 保持和分片 JSON 报告](tools/loadgen/README.md)
做本地回环验证。测试证书和私钥
只生成在 `build/` 中。push / PR 时 GitHub
Actions 在 macOS 与 Linux 双平台跑全量 `ctest --preset dev`
（`.github/workflows/ci.yml`；预设名集中在工作流的 `REALMMESH_CI_PRESET`，验收报告按
`scripts/build-dir.sh` 解析出的构建目录上传），CI 的 QUIC 路径仅在 Linux 覆盖。

CRAP、重复代码和变异测试入口见[质量检查说明](docs/agents/quality-checks.md)。
它们按需生成报告，不进入 CI，也不替代上述测试与验收。

## License

许可证尚未确定；正式添加许可证前默认保留所有权利。

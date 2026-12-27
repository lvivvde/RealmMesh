# RealmMesh 接入架构

## 服务拓扑

```mermaid
flowchart LR
    Client[Windows 客户端参考目标]
    LoginVerify[Login Verify HTTPS/JSON]
    Queue[Queue HTTPS/JSON]
    Realm[Realm :7100 TLS/TCP]
    Gateway[Gateway :8000]
    Quic[QUIC + TLS 1.3]
    TlsTcp[TLS 1.3 / TCP fallback]
    Etcd[etcd v3 Lease / Watch]
    PlayerData[(MongoDB Player Data rs0)]

    Client -->|HTTPS 账号校验| LoginVerify --> Client
    Client -->|HTTPS 取号/轮询| Queue --> Client
    Client -->|0ms| Quic --> Gateway
    Client -->|350ms staged race| TlsTcp --> Gateway
    Client -->|直连票据入场| Realm --> Client
    Realm <-->|选角后 mTLS| Friend[Friend Service]
    Friend <--> Etcd
    Friend --> PlayerData
    LoginVerify <--> Etcd
    Queue <--> Etcd
    Realm <--> Etcd
    Gateway <--> Etcd
    LoginVerify --> PlayerData
    Gateway --> PlayerData
    Realm --> PlayerData
```

LoginVerify 是登录链路第一站(无状态 HTTPS JSON 服务,#41):校验账号后签发身份
Token。验签(Argon2 + 账号源查询)不在 poll 线程执行:`LoginVerifyDispatcher` 把
`POST /v1/login/verify` 交给有界工作者(`verify_workers`/`verify_capacity`),
`HttpServer` 挂起该响应、工作者完成后由属主线程补发;满额即回 `503` + `Retry-After`
(code `1005`,客户端退避后重验),`/healthz` 与 JWKS 仍在 loop 线程即时应答(#98,ADR-0007 补记)。
`verify_busy_total` 记录分发时没有交给验证工作者、直接生成忙碌响应的请求次数。
`verify_requests_total` 只统计进入验证处理器的请求。账号校验拒绝和后端故障另计。
Queue 负责取号与放行(#42),放行时另外签发与身份绑定的 Admission Grant。
Queue 在返回 `202` 前确认发号映射和递增后的队列快照已共同提交。同一未过期身份重试恢复原号。映射随身份过期租约回收，轮询仍不建立逐客户端会话状态。
客户端带身份 Token 与 Admission Grant attach 到 Gateway,Gateway 从权威玩家数据源重新
检查账号准入状态后，下发只绑定账号与 Realm 的直连票据与候选端点；Realm 单次兑换票据
后完成入场，进入选角阶段，角色的列出、创建与选择都在 Realm Session 里完成（#93）。
候选端点含主机名、数字端口、
协议与优先级,不依赖客户端隐式约定。排队号牌只用于位次查询与找回,网关不接受它。

## Queue Scheduler 持久发号

Queue 的 HTTPS 监听器请求 256 个待接收连接的空间，实际容量受操作系统限制。其他 HTTP 监听器保持默认值 128。监听队列、已接收的连接数和取号请求数分别计数。

Queue 沿用单活动实例和冷备。HTTP 属主线程校验身份并挂起有效的取号响应，继续处理进度、查号与健康检查。每帧最多处理 12 轮就绪事件。取号队列连同正在写入的请求最多 256 个，空闲时当帧提交，无需等待凑满。待提交请求的等待上限为 2 秒，已经开始的事务仍须确认结果。满额、等待过久或无法确认的请求返回 `503/2002` 和 `Retry-After: 1`。回复前若身份已经过期则拒绝签发。

唯一的发号工作线程按接收顺序将请求拆成每组至多 32 项。组内相同 `identity_jti` 共用号码。etcd 事务检查每个映射键的版本为零，同时写入带租约的映射和一份推进后的快照。遇到旧身份时，从事务失败分支取得同一快照与所有相关映射，保留原号码和原始签发时间，再为缺少映射的身份提交一次。响应丢失时回读整个待确认集合。先前已确认的组仍可应答，无法确认的组不签发。工作线程写入期间，属主线程暂停放行快照写入，避免旧水位覆盖新水位。提交状态无法查明时停止发号和放行，须重启并重新装载权威状态。

构造事务时按实际条数预留数组空间，直接序列化已有放行历史，只在生成的快照中加上待发新号数。属主线程应用已确认的快照后，按同一时刻读取一次放行水位和放行速率，供本次返回的所有回执估算等待时间。号码、原始签发时间和身份截止时间仍逐项处理。

[QueueStateStore](../game/queue/include/realmmesh/game/queue/queue_store.hpp) 保留单次调用入口 `issue_or_recover`，由基类转成一项的批次。自定义存储需要实现 `issue_batch` 和 `issuance_blocked`。成功时按输入顺序为每个请求返回一份回执，包括重复身份，并返回同次确认的快照。回执数量不符或调用失败时不签发。若提交状态仍无法确定，`issuance_blocked` 必须返回真，存储也要拒绝旧快照写入。

`issue_in_flight` 记录待提交和正在处理的取号请求数。`issue_batches_total` 记录已确认的组数，包含找回原号的组。一次混合请求可能触发多次 etcd 事务。`tickets_issued_total` 按已确认的下一号码减一计数，重复取号不推进该指标。`issue_blocked` 为 1 时应先恢复权威存储，再重启 Queue。性能口径见[取号实测](research/queue-issuance-2026-12-26.md)。

同一时刻只允许一个 Queue Scheduler 发号。etcd 可以由多个投票成员复制数据。Queue 的 `etcd_endpoint` 是单一地址。该地址存活且多数派选主完成后，写入可由新 leader 确认。失去多数票或配置端点不可用时，无法确定事务结果的 Queue 会封锁写入。即使网络随后恢复也须先停止原进程，再从权威存储冷启。现场判定见[多副本验收步骤](operations/queue-replica-acceptance.md)和[实测记录](research/queue-replicas-2026-12-26.md)。

每帧结束时 Queue 通过 `MetricsRegistry::update_scalars` 在一次写锁内发布已确认号数、放行水位、速率、队列长度、在途数、封锁状态和两种批次增量。尚无放行时不创建放行批次序列。`render` 在同一读锁内复制计数和当前值，保证单次抓取中 `tickets_issued_total - released_number = queue_length_est`。不同服务之间的抓取仍有时间差。

### etcd 连接与跨虚拟机验收

服务发现、额度、Queue 存储和 Admission Grant 消费记录共用 `framework/cluster` 的 etcd HTTP 客户端实现。使用 `https://` 时，每个客户端按端点复用连接，最多缓存四条空闲连接。取出和归还时才加锁，DNS、握手和读写均在锁外进行。失败连接不归还。客户端只信任指定 CA 并验证主机名或 IP，必须提供客户端证书与私钥。明文回环的默认配置保持原样。

多副本专项可让三个 etcd 投票成员各自运行在独立 Linux 虚拟机，控制机同时运行探针与单个 Queue。SSH 只用于控制测试进程，客户端 API 和 Raft 流量直接走双向 TLS。压测机和投票成员共用物理宿主时，CPU、存储设备和调度仍会相互影响。部署和核验见[跨虚拟机运行](operations/queue-replica-acceptance.md#跨虚拟机运行)。

### 从放行到 Realm 入场

Gateway 以两阶段方式消费 Admission Grant。etcd 预留成功后，Gateway 保留这次预留的所有者、序号、两个截止时间与记录租约 ID。正常提交时直接以完整预留值和租约为条件写入已消费状态。比较失败时同一笔事务返回当前记录，用于识别已提交、过期或被接管的预留。存储回复不确定时停止接纳，详见 [ADR-0009](adr/0009-identity-bound-admission-grant.md)。

Queue 的 `released_number` 代表放行水位。Gateway 的 `edge_handoffs_total` 只在 Handoff 命令成功入队时增加，发送队列满后重试不会重复计数。Realm 在兑换票据并建立会话后增加 `realm_entries_total`，收到有效的已认证心跳请求时增加 `realm_heartbeats_total`。帧尾 `realm_sessions_active` 读取在线账号数，排除被顶替的旧会话。

`game::client::LoginChain` 在一次连接 Gateway 并等待 Handoff 的过程中，单独跟踪连续的可重试 Attach 失败。默认本地等待从 200 毫秒逐次加倍至 1600 毫秒。拨号失败、Attach 成功或重新进入这一阶段时重置本地等待。Admission Grant 到期会结束本地等待，若仍有登录时间就重新验证身份。服务端建议优先，等待上限为 5 秒。两种等待都受登录总时限约束。

[入场专项](operations/login-entry-acceptance.md)启动四个独立服务和隔离 MongoDB，使用实际发布的 Admission Budget。每个压测分片用互不重叠的账号运行 `game::client::LoginChain`，保持 Realm Session 并发送心跳。保持窗口结束后，主线程和已结束登录的工作线程共同执行最后一次探测，最多同时探测本片登录槽数个会话，统一在窗口结束后三秒截止。验收脚本按同一时钟采样四个进程，结合分片结果、放行批次、号牌映射和消费记录对账。峰值取 Realm 同时在线采样的最大值。

## Friend Service

`deploy/friend/main.config` 以独立进程启动好友服务。ServiceHost 负责注册与租约，`game/friend` 负责好友申请队列、好友名单和好友黑名单。服务端按通过 mTLS 校验的精确 DNS SAN 查 `friend.realm_ids`，再从角色权威资料核对账号、Realm 和角色编号。目标角色可以离线。

参考客户端和浏览器兼容进程在当前 Realm Session 使用[好友玩家协议](protocol.md#好友玩家协议)。Realm 只接收 1911，拒绝玩家提供账号、操作者和内部截止时间。服务间的 1901/1902 仅走 mTLS。默认配置关闭玩家入口，演示启动器在临时配置中启用。启用时，Realm 校验服务发现、实例身份映射和完整名单所需的帧容量。

帧线程通过 `RealmSessions::prepare_friend_call` 绑定已选角色。`RealmFriends` 维护独立的好友服务订阅，四个工作线程共用一个 `FriendClient`，每个会话最多一个在途查询或修改，整池最多 64 个，满时返回 `BUSY`。5 秒预算从提交前开始，涵盖队列等待。工作线程只持请求、绝对截止时间和对会话授权的弱引用。关闭或顶替使尚未开始的任务失效。帧线程只把任务编号与连接均匹配的回复送回原会话。

已经开始的调用仍可能完成，旧会话结束不能证明修改未提交。玩家端保留修改编号、原签发时间和参数，重新选中同一角色后可按原编号确认。演示网页按角色在当前标签页保存待确认修改，好友面板按需取回完整名单。好友服务故障不占用 Realm 角色数据工作线程。

**好友在线状态与好友通知**

启用好友入口的 Realm 在选角成功时为每个会话生成随机 16 字节标识。`RealmPresence` 按到期时间安排续期，共用 `FriendClient`，独立使用两个工作线程，最多两批在途，每批至多 32 项，调用预算 2 秒。正常完成后 2 秒再次调度，同一会话不会并发续期。关闭或顶替立即取消本地调度，已发出的会话进入最多 1024 项的撤销队列。队列满时最旧项靠到期收回。迟到的同步结果必须仍匹配连接和会话标识才可投递。

好友服务先批量验证同一 Realm 内全部账号与角色的归属，再在快照事务中批量更新 `friend_presence`。主键含角色与会话标识。续期把 `expires_at` 推至 10 秒后，只有首次插入才能把 `closed` 设为假。撤销写入关闭标志并保留 10 秒，覆盖已发出 RPC 的最长 5 秒预算。撤销只匹配原会话，迟到的续期不能重开它。进程崩溃及丢失的撤销由租约到期处理。

好友名单按 `(_id.owner, closed, expires_at)` 索引一次查出仍在线的好友。查询要求租约未关闭且时间未到，TTL 索引只负责回收过期行。这个判断可能受同步延迟、服务中断和时钟偏差影响，不参与权限检查或好友关系写入。好友申请队列和黑名单均不查目标的在线状态。

登记 `WATCH_UPDATES` 只修改本地订阅。每批按需读取订阅角色的名单，合并查询他们的好友在线状态。好友服务对按角色排序的有效申请、好友及其在线状态分别生成 16 字节摘要。名单版本、发出的申请、黑名单和租约续期时间均不参与比较。Realm 首次成功或从失败恢复时给出完整提示，此后仅在摘要或申请数变化时发送 1913。通知可合并，详情始终通过原名单查询。

单个角色的名单文档解析失败或超出协议上限时，好友服务为该角色的各订阅会话标记本轮快照不可用。已通过归属检查的会话仍能一起续期，其他角色正常接收快照。Realm 在受影响的会话上保留订阅、清除上次比较用的摘要并暂缓通知，恢复时重新提示。数据库操作失败仍使整批失败，普通名单查询和修改照常拒绝损坏的数据。观测已发送通知、整批同步失败、单会话快照失败和撤销队列溢出分别看 `realm_friend_notices_total`、`realm_friend_sync_failures_total`、`realm_friend_snapshot_failures_total` 和 `realm_friend_leave_overflow_total`。

`FriendClient` 通过 Service Resolver 订阅 `friend`。etcd 的每个订阅同时只进行一次刷新，从发起查询到交付完这一批事件为止。初始快照也遵守这一顺序，避免注销事件先于加入事件送达，或迟到的查询把已移除的实例加回缓存。范围响应有错误、未返回完整结果或键值数量不符时保留上次完整快照。查询、租约撤销与回调都在注册表锁外执行。每个订阅的回调只持有自己的缓存，取消前取出的事件即使延迟送达也不会污染新订阅。

Service Registry 首次登记时通过 etcd 事务确认实例键不存在。续约时，事务先核对实例键仍绑定本进程持有的旧租约，再换上新租约。若旧租约已经失效，只能按首次登记的条件重新申请空位。同名实例已接管时，迟到的续约无法改变它的地址，旧进程退出也只撤销自己持有的租约。

每个注册单独维护已确认的附属键。申请新租约期间，Gateway 和 Realm 仍能更新自己的 Admission Budget。写入额度时，事务要求实例键继续绑定本注册的租约。续约拿到新租约后，只锁住这一个注册，复查注册仍有效且租约没有改变。实例和所有已确认的附属键在同一笔事务中换租约。等待中的写入取得锁后重读编号，注销也按同一顺序移除注册。网络请求不持有注册表全局锁。

续约回执丢失或格式错误时，只读比较实例键是否已经绑定新租约。确认后采用新编号。仍无法确认时保留候选租约，暂停附属键写入。下次续约逐一核对候选，只有 etcd 确认已过期的编号才能直接移除。新一轮迁移成功后先尝试撤销仍可能生效的候选，再允许注销操作继续。若撤销回执丢失，已确认的新租约仍可更新额度，后续续约或注销会重试撤销。这样，迟到的补登记请求在租约撤销后无法重新发布已注销的实例。

一次调用读取一份完整快照，从本地允许列表中选出通告了 `friend_internal` TLS/TCP 端点的实例。通告地址只接受数字 IPv4，避免同步域名解析占用请求时间。客户端按实例编号排序，轮换每次调用的起点，角色和 Realm 均可跨实例访问。后续调用使用加入、注销或租约过期后的新快照。

调用在调用方的工作线程同步执行。每个客户端默认最多接受 16 个在途调用，`max_in_flight` 范围为 1 至 64，满额直接返回 `Busy`。客户端没有待执行队列或独立线程，每个在途调用同时最多持有一条连接。最多顺序尝试三个不同实例，每次将剩余时间按剩余尝试数均分，整体上限为 5 秒。`stop()` 关闭入口，中断拨号与读写等待，等在途调用退出后取消订阅。已发送的操作可能仍会提交，调用方按[未知结果处理约定](protocol.md#好友服务内部-rpc)确认。

MongoDB 的 `friend_lists` 以角色的 Realm 和角色编号为主键，每份文档保存去重的好友、收到的申请和该角色的好友黑名单。一次修改在同一快照事务内读取并写入双方文档，以版本递增使同一角色的并发容量检查产生写冲突。业务规则按操作者和目标判断，写入时统一按 `(realm_id, character_id)` 升序保存双方文档，避免两个方向的请求各写一侧后反复冲突。`friend_mutations` 以修改编号为主键，与修改结果一起提交。提交使用 majority 和 journal 确认。其他服务通过 RPC 修改好友数据。

每个实例启动时加载三项容量，并要求出站缓冲至少能容纳一个带长度头的最大帧。名额检查只约束新增。降低上限不会重写名单，查询仍返回全部有效条目。好友名额按双方分别检查，申请名额按接收方检查，黑名单名额按持有者检查。已达或超过上限时，删除、拒绝、解除拉黑和过期回收仍然生效，重试已提交的操作仍返回原结果。

首次拉黑时，服务先检查持有者的黑名单名额，再将目标加入名单，解除双方好友关系并清理两个方向的申请。任意一方仍在屏蔽对方时，双方申请、交叉申请和显式同意都返回 `BLOCKED`。并发修改按事务提交顺序生效。每份黑名单独立，解除一侧的拉黑不影响另一侧，也不会恢复旧关系。重放已提交的修改只返回原结果。

未使用过黑名单的角色沿用 `friend_lists.friends` 数组。首次拉黑成功时，持有者的 `friends` 原子升级为含 `members` 和 `blocklist` 两个数组的文档。`requests` 保持原位置。旧实例要求 `friends` 为数组，遇到新格式会返回 `UNAVAILABLE`，避免在未知屏蔽关系的情况下建交。解除最后一项后仍使用新格式。

启用拉黑前须升级调用端并排空旧实例。已有新格式文档时，只能直接回滚到仍支持该格式和 `BLOCKED` 的版本。退回更早版本须先停写，确认所有黑名单已清空、相关修改已过重放窗口，并将新格式的 `members` 迁回旧数组。服务不会自动降级或丢弃屏蔽记录。

好友服务只读 `characters`。核验操作者时以账号、Realm 和角色编号共同匹配，核验目标时只按 Realm 和角色编号匹配，两种查询都只取回角色编号。展示好友申请队列或名单时，在同一快照中批量读取角色编号、Realm 和当前名字。Realm 建角与好友服务共用 `game/common` 的角色名字长度上限。好友服务按 UTF-8 字节数校验已有名字，编码后按完整 Envelope 检查[单帧上限](protocol.md#好友服务内部-rpc)。

每次事务先核验操作者的角色归属，取得快照后再读取当前时间，复核修改的签发时间和截止时间。两侧申请以这个时刻判断是否有效，等待首次读取期间到期的申请不能再被同意。事务因写冲突重试时，服务重新读取双方名单并检查名额。显式同意或交叉申请成功时，服务给双方记录相同的建立时间，各占一个好友名额。任一方满额时，有效申请仍然保留。删除后在重放窗口内重试旧申请或同意只返回原结果，不会重新建立关系。

好友申请沿用首次申请的有效期。采用默认七天的记录沿用原格式，使用较短有效期时在 `requests` 元素保存 `lifetime_ms`。所有实例升级后才能缩短有效期。要退回不识别该字段的版本，须先清理已过期的短期申请，并处理仍有效的短期申请，防止旧实例按七天解释它们。各实例应统一签发时间容差，避免切换后重试得到不同判定。

每实例以四个工作线程执行数据库事务，合计最多 64 个在途操作。每轮先核对调用身份，超过本轮提交额度的请求返回 BUSY。`/metrics` 中 `friend_requests_total` 统计成功解码的请求，`friend_ingress_rejected_total` 统计坏帧或回复无法入队导致的连接拒绝。[好友服务设计](specs/2026-11-07-friend-service.md)

## Scene 逐步业务拓扑（S1–S5）

阶段 4 的逐步交付契约见 [Scene 参考业务规格](specs/2026-10-17-scene-reference-loop.md)。
首个闭环为一个独立 Scene 进程承载一个分片、两个角色移动互相可见；随后才实现双实例
转场、动态加入与排空、完整故障验收。S2（#162）已实现单分片进入与移动互见；S3（#163）已实现静态双实例转场与归属恢复，S4（#164）已实现动态加入、承载 CAS、同分片重建与排空，S5（#165、PR #174）已完成并合并，冻结源码的[最终验收记录](research/scene-s5-acceptance-2026-10-23.md)保留双平台全量与各三次完整Scene证据。
S1（#161）已在 `proto` 定义客户端与内部 Scene 线契约、在 `game/common` 提供严格编解码，
并让既有 `MongoPlayerDataStore` 实现窄 `RealmSceneStore`：独立 `character_scenes` 记录以
角色为键，majority/journal 条件写同时提交归属、落点与最后幂等结果。驱动继续私有，复用
原连接池与自动化隔离副本集；测试命令只在独占的确认失败注入副本集中启用。S2 新增 `game/scene` 的 `SceneModule`，静态模式持有单分片 `SceneShard`，
通过独立 mTLS EdgeRuntime 接收内部消息，配置分片 1 或 2。Realm 的 RealmScenes 编排线程
通过私有协程等待 future，每个实例持有独立的有界 TLS IO 执行器；场景数据使用惰性启动的
四线程有界池，复用既有 BoundedWorkPool，与训练池隔离。线程只完成 future，状态迁移均在
编排线程恢复；每角色（含旧、新 Realm Session）串行处理指令，实例间不会互相等待。
停机先结算已发出的场景写，每会话只尝试一次持久清理，不再续发移除重试；在途调用沿用
原截止，随后关闭实例链路让 Scene 回收成员。数据库故障时保留已确认落点与旧归属事实，
由新 Realm incarnation 重新绑定，不以无限清理重试阻塞进程退出。
每实例至多 64 个指令（含排队、执行和未收结果），会话 1+8；最多两个实例、128 条编排记录、
1024 条客户端输出和 1024 条内部推送，数据池上限 256，内部操作与排队总截止均为三秒。
Realm Session 关闭先使场景绑定失效，再按旧版本异步撤销；
激活失败保留已提交事实，按同一指令恢复，不返回“确定未提交”。客户端经独立窄接口
`SceneSession` 复用现有 Login Chain，心跳/训练等待期间有界缓存 Scene 推送。

Realm 对 `scene` 声明可选发现依赖，不设置启动等待；发现只选端点，服务 CA 与精确 DNS SAN
允许列表完成身份校验。静态模式初次仅以 `SNAPSHOT + scene_incarnation=discover` 探测已认证服务的
运行 incarnation，之后每个请求严格校验；此探测不能执行角色变更。默认四服务登录拓扑仍可
独立运行，Scene 通过显式配置启用；完整 Scene 验收使用独立 Realm、两个 Scene 和入口组进程。Resolver 按明确 instance_id 返回
端点，不用全局权重替代角色绑定目标；发现仍不能授予归属。服务端目标允许列表配置目标落点，
转场先准备 B，再用 MongoDB CAS 提交新版本/落点/结果，B 激活并交付快照；A 的条件移除独立
重试，不阻塞 B 的移动。目标提交后的恢复不回滚 A，Realm/Scene 重启后读取最后序号及落点，
用下一 EnterScene 序号取得新版本；旧版本持久写与旧实例事件均被拒绝。
SIGKILL 后同名进程需等旧注册租约失效再注册，不抢占仍有效的注册。Scene、Realm、Chat
与 Friend 的重启验收通过 `EtcdServiceRegistry::registration_exists` 查询精确注册键的数量。
等待整个服务退出时查询服务前缀。只有本次查询成功且目标键数为零才继续。
未能解码的实例仍占用注册键，普通服务发现会过滤这些记录。查询失败或响应不完整时继续等待。
解码发现记录时只接收 1 到 65535 内的 JSON 整数端口，过滤非法端点后仍保留同一快照中的其他可用实例。
历史诊断 `last_error()` 不参与判断。

动态模式将逻辑分片与实例 IO 槽分开：Realm 仍只维护至多两个独立 Peer，分片 1/2 可以由
同一个实例承载。发现完整快照、mTLS 精确身份与 `STATUS` 业务就绪共同决定候选；已活跃
承载不自动重平衡。`ServiceResolver::endpoints()` 仅拷贝完整已交付缓存，初始化失败或
差分发布中返回未知，避免把临时空列表当成故障；帧线程不执行网络查询。端点变化使 Peer
关闭旧连接并重新认证本次 incarnation。只在旧注册消失或已认证新 incarnation 后恢复承载。

`MongoPlayerDataStore` 的窄 `SceneShardStore` 管理 `scene_shards` 与 `scene_instances`。
Scene 在宿主注册成功的 `started()` 边界发布业务 incarnation；之后数据库访问由独立的
四线程、64 容量工作池执行，每条 mTLS 连接至多排队八条请求，校验结果回到 Scene 帧。
Scene 按稳定 shard_id 持有至多两个状态机；角色 Route 带承载版本，分片事件 incarnation
由进程 incarnation 与承载版本组成。相同物理实例的两个分片不混用快照或事件水位。

分配事务先匹配未排空实例的 incarnation 并写接纳栅栏，再 CAS 分片记录。实例排空事务同时
关闭该实例接纳并标记其全部分片；与分配写冲突，不能在排空完成后落入新分片。承载版本只在
更换或释放时递增。动态角色提交在同一事务中匹配并写分片栅栏与角色条件更新；只有快照读
不足以防止承载变化与旧写之间的写偏斜。公共头仍不含驱动，服务之间不相互链接。

排空控制复用专用 mTLS 允许的 Realm 服务身份，`realm_mesh_scene_control` 提供状态、尝试
标识与截止。Realm 逐角色以 S3 转场消耗下一场景序号，保留客户端原先已派发的写结算顺序；
提交后目标恢复和源条件移除都计入未完工作。目标无容量时保持源分片服务并报告未完成，截止
后标记失败，重复尝试不重置截止。确认成员/准备清空、无在途写及未完迁出后才释放分片。
完成后实例业务停用，管理端点与发现注册保留供核对，再由运维停止进程；不会提前注销伪造完成。


## Chat独立服务与频道排序（C1–C5）

C1（#176、PR #182）已合并。C2（#177）新增`game/chat`，仅由`apps/mesh_host`注册`chat`
模块。`ChatConfig`是轻量值，Lua解析留在实现文件；`ChatChannels`由Chat帧单线程拥有，
负责三个配置频道的Epoch/水位、活动链路、资格、最后回执、令牌桶及计数/字节预算。
没有MongoDB依赖，也不依赖其他服务或`game/client`。默认四服务登录拓扑保持独立。

`ChatModule`直接拥有独立的非阻塞TLS/TCP Transport，每tick以零等待轮询；没有通往Realm
或Scene帧的同步调用。监听最多16条连接（含握手），固定专用ALPN和服务CA，只允许配置指定的
单个Realm精确DNS SAN；HELLO还必须匹配realm_id、Realm实例名和本Chat实例名，之后每次
操作核对精确链路代次。HELLO替换旧链路时先释放旧资格和队列；迟到关闭不会删除新链路。
宿主沿用通用ServicePublisher注册发现，发现不是授权；未发HELLO的已握手连接1秒内关闭。

请求入队和未取走回复共同占64个名额，每链路最多8个排队，每资格一个SEND在途；每轮最多
执行64请求，并最多消费64个待分发事件（含已失效资格的丢弃）。排队总截止1秒，过期不执行。
公平扫描会跳过本轮已服务的发送资格。活动JOIN重试回原W/最后回执，LEAVE先到也推进链路
highest_seen_generation；旧JOIN不复活资格，旧LEAVE不删新资格。空频道保留水位。

Accepted前预留全部接收者的序列化推送、回执和原文缓存；预算不足不推进任何序号。提交后
下游发送失败不能撤销回执或复用水位。待分发至多1024事件/4MiB，TLS每链路出站至多1MiB；
TLS拒绝即关闭该链路并回收资格，重连从新W加入。未知wire字段可解析，但不留在资格缓存或
放大到扇出。每资格5条/秒、突发10；Realm跨频道角色合计限流、未收结果预算和客户端队列由C3实现。

TLS新增可选`max_receive_batch_bytes`原生预算，默认0保留既有策略，仅Chat设64KiB；
预算结束后，下一poll会继续消费SSL已缓冲输入，不依赖新的fd可读事件。它是通用传输工作量
约束，framework仍不认识Chat字段或身份。运行方式见[Chat服务说明](operations/chat-service.md)。
C2覆盖真实生产进程mTLS、etcd、SIGKILL/同名重启、正常停止与单帧TLS输出预算拒绝；C5另以
生产1MiB上限和握手前收紧接收窗口的真实慢端验证积压饱和，二者不混作同一证据。

### Realm异步接入与参考客户端（C3）

`RealmChat`由Realm帧维护最多64个角色（待撤销/未收完成也占名额）、每角色两个资格。
`RealmSessions`在选角、关闭和顶替时通知它；客户端只选择频道种类，资格中的角色、会话绑定、
Realm incarnation与Scene Binding由服务端派生。`RealmScenes::chat_binding`以原子共享快照发布
已确认且已激活的归属；接纳转场后立即暂停源Scene Channel，Chat清理不参与场景持久流程。
旧资格撤销/在途完成结算前不安装第三个资格，顶替的新会话有界等待旧资格退出。

每个配置承载有独立`chat_detail::Peer` IO线程、8项排队及64项总在途预算，完成未被帧取走
不归还预算。帧不执行连接、发现或读写等待；开启发现时只在连接IO中查精确Chat实例，仍校验
CA、精确SAN及HELLO，缺失不选其他承载。总截止1秒含排队/发现/认证，业务操作在剩余窗口内
至多同号/原参数重试一次；失败链路使旧资格失效，旧SEND不能在重连链路派发。加入最多自动
尝试3次，之后显式GetChatState才重启有限尝试。角色令牌桶跨两频道/承载合计5条/秒、突发10；顶替/重登继承同角色预算，离线桶保留至完整回填后才回收，最多64个。

JOIN完成前保留后续推送；每客户端缓存同时限制256项/256KiB，按完整资格、Epoch与原W过滤。
帧交付推进通知水位，SEND回执不推进；缺口/溢出明确暂停并重新加入。EdgeRuntime与TLS仍沿用
各自出站预算，TLS满额关闭该Realm Session。客户端`RealmSession::chat()`提供窄`ChatSession`，
复用既有连接，分别保留Scene及Chat通知，两个缓存均按数量/字节限制；等待心跳、训练或场景
回包不会吞掉Chat推送。客户端发现缺口发ChatUnavailable，缓存满则关闭会话；原Unknown遇到
旧资格重试被拒仍保持Unknown，不自动换号/资格重放。运行与测试见[接入说明](operations/realm-chat.md)。

### 双Scene/双Chat转场隔离（C4）

C4在生产服务入口组上配置两个精确Chat承载：Chat A唯一承载Realm Channel与分片1的
Scene Channel，Chat B唯一承载分片2的Scene Channel。Realm仍为每个承载保留独立Peer与链路，
etcd只解析目标`instance_id`，任一承载缺失时不把它的频道改投另一实例。跨Scene角色继续共享
Chat A上的Realm Channel及同一顺序；Scene Channel只随逻辑shard_id变化，不随Scene承载实例变化。

真实多进程旅程复用动态Scene拓扑与隔离MongoDB，覆盖显式转场、同分片换承载重建和排空迁移：
源Scene Channel在转场开始后停止交付，目标激活后安装绑定新Scene Binding的资格；旧资格发送与
旧场景条件写均被拒绝，Realm Channel资格和Epoch不重置。停掉Chat B时只有分片2频道失败，移动、
转场、训练、心跳以及Chat A承载的频道继续；同名Chat B在旧etcd租约消失后重启，产生新Epoch，
客户端从新W继续。每例核对MongoDB场景序号、Confirmed Location、Scene Shard Ownership及服务、
数据库夹具、etcd和监听回收。该证据不把转场与Chat声明为跨服务原子提交，也不替代C5的真实慢端
积压与组合故障总验收。

### 组合故障矩阵与阶段验收（C5）

C5聚合C1–C4的协议、状态机、mTLS、Realm接线、参考客户端及双承载旅程，新增Realm SIGKILL
同名重启旅程和生产1MiB Chat TLS慢端积压。Realm重启等待旧etcd租约消失后才同名启动；Chat
保持未重启频道的Epoch/水位，但旧链路资格和最后回执被清理，新Realm从新活动链路显式JOIN。
Chat重启则产生新Epoch，旧Epoch/Unknown不被改写为确定失败或自动重放。客户端256条/256KiB
通知缓存溢出与Chat服务端出站满额分别测试：前者关闭该参考客户端Realm Session，后者依据
结构化`outbound_queue_rejected`日志确认真实TLS已有积压后关闭Realm–Chat链路；不能互相替代。

`scripts/run-chat-acceptance.sh` 使用所选 preset 的实际 binaryDir 和公共构建预算，核对运行前后的
工作区与配置 SHA256。报告逐例对照 CTest 发现清单、JUnit、原始 GTest、必需分组与故障矩阵。
多进程旅程保留数据库和回收属性。各进程的结构化日志按服务实例核对，慢端日志还要证明真实
TLS 出站满额。每份 Chat 或 Realm 的 HTTP 样本独立核对零值拒绝计数和三种发送结果。
缺项、重复、跳过、失败或运行中源码变化均非零，
每轮目录连同tar.gz和SHA256保留，macOS/Linux CI再以
`chat-c1-c5-<OS>-<run>-<attempt>` artifact持久上传且缺文件即失败；configure失败在已有登记时
仍写actual binaryDir，否则落到`.local/acceptance/chat-reference-loop/`。该入口证明本机TLS/TCP多进程边界；双平台当前源码全量、
各三轮完整Chat和Linux QUIC/M1–M4仍由阶段门禁及CI记录，不因一次本机报告自动宣称完成。

## 目标业务拓扑（规划中）

以下是 [README 必做路线图](../README.md#必做路线图) 的目标边界，不是当前运行拓扑。
客户端完成现有登录链后保持与 Realm 的长连接；Realm 负责会话、角色入口和业务消息路由，
Scene 实例负责权威场景状态，Chat 实例负责场景内与跨场景的在线消息路由。Gateway
仍只负责登录，不中转业务流量。

```mermaid
flowchart LR
    Client[客户端] -->|登录后长连接| Realm[Realm 会话与角色入口]
    Realm -->|场景指令 / 转场| SceneA[Scene 实例 A]
    Realm -->|场景指令 / 转场| SceneB[Scene 实例 B]
    Realm -->|在线聊天| Chat[Chat 服务]
    Realm & SceneA & SceneB & Chat <-->|注册 / 发现| Etcd[(etcd)]
    Realm --> CharacterData[(角色与落点持久数据)]
```

`scene` 是已接入的服务身份，支持分片1/2动态承载、同分片重建与排空；
场景或地图本身不是新的服务身份。Realm 需要为角色确定唯一场景归属，在跨实例转场、
Scene 实例动态加入与排空时保持路由一致。两个玩家在同一场景移动时应互相看到状态；
Scene 故障不能拖垮其他场景，受影响玩家可以重新入场并恢复已确认的角色落点。
Chat 作为独立身份提供场景内及跨场景频道，保证在线同频道消息顺序与失败反馈；
Chat 故障不阻断场景业务。聊天记录与离线补投不在已承诺范围内。
阶段5的[Chat规格](specs/2026-10-23-chat-reference-loop.md)按C1–C5推进；C1（#176）已在
`proto/realmmesh/chat/v1/chat.proto`定义客户端1701–1706与内部1801–1803，
`game/common/chat_protocol`负责严格编解码，`chat_limits.hpp`只暴露轻量资源常量与计数/字节
预留检查。内部与客户端编号白名单独立，C2已注册独立服务并实现认证和排序者，C3已接通
Realm/客户端单Chat闭环，C4完成双承载隔离，C5提供组合故障与冻结报告入口；较后阶段的证据
不改变C1线格式，也不把Chat Accepted升级为持久送达。
规格由Realm派生成员资格，每频道静态指定一个Chat排序者；Chat轮次内的在线受理不等于持久
送达，重启/缺口显式重新加入，转场不等待Chat。依据见[ADR-0016](adr/0016-chat-online-channel-order-and-receipt.md)。

Scene 首版的设计由 Scene 判定移动、Realm 条件持久写入 MongoDB 后确认及广播；
角色场景归属、已确认落点与场景指令幂等结果同文档原子推进。转场与重绑更新归属版本，
旧实例和旧会话的迟到结果不能覆盖新归属。Scene 不直接写角色资料，训练写入不覆盖
场景记录；暂不引入 Redis，理由及对 ADR-0011 的修订见
[ADR-0015](adr/0015-scene-confirmed-location-and-binding.md)。Realm 与 Scene 的内部链路
使用独立 TLS/TCP 监听、双向服务身份校验及 `realmmesh-scene/1`；客户端继续只连 Realm。
长度帧 TLS/TCP 服务端在接入连接时启用 `TCP_NODELAY`，使连续写出的短回复和推送可以在前一段收到 TCP 确认之前发出。

[宿主注册表](../apps/mesh_host/service_modules.cpp)中的每种服务都应能独立进程部署和扩容，
开发环境可同机合并运行。账号、角色和落点的持久数据由对应业务边界持有并复用存储接口，
不预设通用 `storage` 服务。Scene/Chat 参考业务的必做验收限定在本机多进程；既有
Linux 跨机器 M1–M4 验收只针对登录链接入，不作为新业务链的跨机器验证。

## Gateway 建连与会话

```mermaid
stateDiagram-v2
    [*] --> SecureHandshake
    SecureHandshake --> Pending: TLS 1.3 + ALPN 成功
    SecureHandshake --> Closed: 超时/证书/ALPN/协议失败
    Pending --> Established: 身份 Token 与 Admission Grant 校验通过
    Pending --> Closed: 鉴权失败或过载
    Established --> Established: QUIC 地址迁移
    Established --> Closed: primary transport 断开
```

`framework/edge` 的 `EdgeConnectionTable` 以单一 id 空间(`EdgeConnectionId`)记录每条
Edge Connection 的唯一 primary transport 与阶段(pending/established);网关的 Edge Session
与 Realm 的 Realm Session 都沿用所绑定连接的 `EdgeConnectionId`。QUIC 和 TLS/TCP 是初次
连接时的二选一候选，不是一条连接里的双通道。当前没有恢复 token、序列号或重放窗口，因此
已建立连接中断不会透明迁移到另一传输。

`EnterRealmGranted.enter_realm_ticket` 只在 Realm 一处单次消费(重放防护):兑换
成功响应与入场(进入已认证会话态)由同一个 I/O 命令完成,重放或无效票据按鉴权
失败处理并断开。
兑换只校验票据,不读玩家数据:兑换成功即回 `EnterRealmAccepted`,会话交给
`game::realm::RealmSessions`(#93)。Realm Session 单向经历选角 → 游戏中两个阶段:
选角阶段只受理角色列表、创建与选择,选定后进入游戏中,可训练，并在启用相应服务后执行场景或聊天指令；角色业务阶段不符回
`3003`,会话保留。在线表按账号唯一,同账号新会话入场时,旧会话收到
`RealmSessionDisplaced`(1409)后关闭，旧写可能已提交。Realm 丢弃旧结果，只有当前会话的在途任务编号匹配才结算。
旧连接已提交训练、书信任务、换装或补给兑换到工作池时，新连接选中同一角色会等待旧任务结束或过期撤回，再从 MongoDB 读取经验、背包和任务进度。等待计入新请求的预算，其他账号和角色仍可选角。
角色数据访问(`RealmCharacterStore`)在有界工作者上执行,不阻塞 Realm 帧,同一会话的
请求按到达顺序逐个处理;工作者在途数或单会话未决数达上限回 `429` 加
`retry_after_seconds`,数据源故障或训练规则运行时出错回 `3010`,会话都保留。训练规则是 Lua 脚本
(`realm.training_rule_file`,默认 `configs/services/realm/training.lua`),启动时加载并
以经验 0 试调,失败即启动失败、不热更;训练按会话递增序号幂等写入(`seq == last + 1` 写,
`seq == last` 回放上次结果,其余回 `3009`)。Realm 必须配置 `player_data.uri`,
缺少角色存储即拒绝构造。消息与错误码见[协议](protocol.md#realm-session-业务)。

Gateway 的业务帧不再编排 attach、拉取、重试与 Handoff 的分步 helper。每帧只取得
当前 Realm 端点并调用一次 `GatewayLoginPipeline::advance`;该管线是
`pending → fetching → handed-off` 阶段、Admission Grant 验证与按 `identity_jti` 的
集群单次消费、连接/拉取额度、账号拉取结算、直连票据、收尾与指标的唯一权威。`EdgeRuntimePrimaryTransport` 把真实
runtime 事件/命令接入管线；生产装配使用有界异步 `PlayerDataAccountFetchPort`，查询在
`fetch_workers` 个工作线程上并发完成，提交满载时背压；单次拉取超过 `fetch_timeout_ms`
即按失败结算（迟到结果丢弃）。账号不具备准入资格（封禁、白名单外）直接以
终态 `1007` 拒绝、不重试；数据源不可用按管线策略重试，耗尽后以 `1008` 加
`retry_after_seconds` 拒绝，Admission Grant 已消费，客户端退避后重走 Login Verifier
（#98）。结果按低基数上报。延迟实现只用于
未配置数据源的隔离测试。

权威玩家数据源由 [ADR-0011](adr/0011-mongodb-authoritative-player-data.md) 定为
MongoDB 副本集（开发与 CI 为单节点 `rs0`），取代 ADR-0010 的 SQLite。`MongoPlayerDataStore`
同时实现 `AccountStore`、`PlayerDataReader` 与 Realm 的 `RealmCharacterStore`：准入事实
与角色写入以 `writeConcern: majority, j: true` 同步写入，读取使用 `readConcern: majority`，
登录链两处读取（认证、Gateway 复核）与 Realm 的角色读写都直达数据库、不经缓存。角色名
在同一 Realm 内由唯一索引保证不重复，每账号角色数上限在事务内判定，训练序号以
`last_training_seq == seq - 1` 为条件原子推进。选择角色先核对归属、再单写账号的「上次所选」，
不开事务——这偏离 ADR-0011「选择角色在事务内完成」的表述：角色既不删除也不改派，
归属一经确认，随后的单文档写没有竞态窗口。任一服务首次连到尚未导入的库时，在事务内一次性导入
`configs/common/accounts.lua`，多个服务同时启动也只有一个导入成功；之后账号口令（Argon2
哈希）、封禁/白名单、角色与上次所选角色都只以数据库为准。找不到可写 primary 或单次读写超过
`player_data` 中的超时上限（选主 `server_selection_timeout_ms`、套接字 `socket_timeout_ms`、
写关注等待 `write_concern_timeout_ms`，默认均为 2 秒；事务的 `maxCommitTimeMS` 与写关注等待
取同一上限；写关注等待长于套接字超时的配置在构造时拒绝），即按数据源不可用失败。
事务用 `start_transaction` / `commit_transaction` 替代驱动固定 120 秒的 `with_transaction`。
`MongoPlayerDataOptions::transaction_timeout` 对应 `transaction_timeout_ms`，默认 5000，
从取得客户端后开始，以单调时钟检查操作间的剩余预算。建角撞号换编号、事务体重跑与提交重试共用这次截止。
每次启动事务，`maxCommitTimeMS` 与写关注等待取原上限和剩余预算的较小值，不向驱动传零超时。
首次出现 `UnknownTransactionCommitResult` 后，只允许重试同一笔提交。即使下一次返回
`TransientTransactionError` 也不重跑事务体。出现未知结果之前，瞬态冲突仍可在预算内重跑事务。
保留官方驱动的 majority、journal、unpin 和提交内部网络重试语义。

`MongoPlayerDataOptions::pool_wait_timeout` 对应 `pool_wait_timeout_ms`，默认 2000，
由驱动的 `waitQueueTimeoutMS` 约束借用客户端的等待。禁止 URI 另行覆盖选主、套接字和池等待上限。
直接访问存储时，池等待和事务预算相互独立。同步在途调用、abort 和驱动析构仍可能占用时间。
启动时的 schema 初始化、Lua 首次导入、登录链与 Scene 跨服务流程沿用各自预算。

Realm 的 `RealmCharacterStore` 使用[独立数据库工作进程](adr/0019-isolated-character-creation.md)。
宿主分派专用启动模式，Realm Session 负责业务阶段和请求顺序。
在 `game/common` 内，CMake 为 Linux 和 macOS 分别选择进程后端，封装可执行文件定位、通信端点创建、写入信号处理和描述符继承。
共用的 POSIX 层处理帧传输、父端监视和进程回收。角色命令在同一处分派并校验参数，校验通过后才连接数据库并执行命令。
已进入游戏的会话再次建角时立即收到 `3003`。对尚在等待选角结果的会话，后续请求仍按顺序检查阶段。
角色列表、建角、选角、训练、送信、换装与补给兑换从 Realm Session 受理时开始计时。
`realm.data_request_timeout_ms` 默认 6000，`realm.data_cleanup_reserve_ms` 默认 1000。
工作截止为受理时间加总预算再减回收预留。会话队列、工作队列、进程启动、IPC、冷连接、读写和重试均沿用该绝对截止。
工作进程启动时按剩余工作时间收紧 `MongoPlayerDataOptions` 各阶段上限。数据库操作之间继续检查剩余时间。
正在执行的驱动调用由父进程在工作截止时终止子进程并用 `waitpid` 回收。
队列中的过期任务直接撤回，先回收容量再判定新请求是否限流。只有确认子进程已退出才返回工作结果，下一可调度帧发送回包。

每次数据库请求启动一个 `realm_mesh --player-data-worker`，并发数由 `data_workers` 限制。
工作进程通过继承的 fd 3 收发[一次私有请求](protocol.md#角色数据工作进程-ipc186)，不继承宿主环境变量及其他业务描述符。
URI 不进入命令行、日志或回复。服务启动时初始化索引、迁移 schema 并按需导入 Lua 账号。
工作进程只读校验副本集和 schema 版本。正常回复后直接退出，交由操作系统回收客户端，避免池析构的 `endSessions` 再次等待网络。
父端消失、收到多余数据或工作时间耗尽时，子进程的监视线程也会终止本进程。

工作进程执行失败时，`realm_data_unavailable` 用 `session_id` 和 `request_id` 关联本次请求。
`released_us` 记录受理到本地回收完成的耗时，`outbox_us` 记录受理到交给出站机制的耗时。
两者由单调时钟计量。客户端独立记录从发起请求到收到结果的时间。

本地资源回收不能证明远端已回滚。Realm 超时返回 `3010`，建角按原名字找回，选角仍可重选，
训练按原序号重放。Scene 写沿用 `SceneWriteUncertain`，按原命令与版本回读。
预算不承诺操作系统暂停、线程饥饿和网络送达时间。配置层级与验收见[请求截止规格](specs/player-data-request-deadline.md)。

手动跨机器开发另提供共享临时库：服务器仅监听回环地址，启用 TLS 与数据库认证，
开发机经 SSH 隧道连接单节点 `rs0`。`player_data.uri_environment` 在 C++ 解析边界
读取私有环境变量，覆盖默认本机 URI；凭据与 CA 保存在仓库外的用户配置目录，
`with-shared-mongodb.sh` 加载它们并按需建隧道。自动化测试保持独立临时库。
共享开发数据允许清空重建，不配置定时备份；操作见[共享库说明](operations/shared-mongodb.md)。

宿主在 listener 启动前完成配置校验、签名材料加载、两个生产 adapter 与管线构造。
管线依赖停止时,该帧先发布零连接/零拉取的不可用额度,再停止 Gateway runtime 并撤销
就绪状态;没有 feature flag、兼容选择器或第二条登录执行路径。

## 客户端竞速

```mermaid
sequenceDiagram
    participant C as Connector
    participant Q as QUIC
    participant T as TLS/TCP
    C->>Q: 0ms 开始安全握手
    C->>T: 350ms 后并发开始
    alt 任一安全握手先成功
        Q-->>C: winner
        C--xT: cancel
    else QUIC 网络不可达/超时/不支持
        T-->>C: fallback winner
    else 证书/ALPN/鉴权/协议错误
        Q-->>C: fatal
        C--xT: 不以错误触发降级
    end
```

握手上限 3 秒，整轮上限 5 秒。仅 QUIC 网络不可达和超时写入 5 分钟负缓存；网络
变化立即清空。0-RTT 关闭，连接竞速期间不发送业务票据。

## 线程边界

```mermaid
flowchart TB
    MsQuic[MsQuic 回调线程] --> Adapter[有界 Transport 事件队列]
    Adapter --> IO[EdgeRuntime I/O 线程]
    Tls[TLS/TCP Event Loop] --> IO
    IO --> Inbound[有界 EdgeEvent 队列]
    Inbound --> Frame[帧逻辑线程]
    Frame --> Outbound[有界命令队列]
    Outbound --> IO
```

MsQuic 回调组装长度帧并发布事件，TLS/TCP 由 I/O 线程驱动 Event Loop。
`try_accept` 把发送响应与 pending→established 迁移放在同一条 I/O 命令中，
发送失败则终结 Edge Connection。本地终结由 EdgeRuntime 生成 `ConnectionClosed`，
无需等待 Transport 上报。各线程如何交接对象、处理队列满和热更新失败，
见[框架与共享领域层的并发、所有权和协议不变量](runtime-invariants.md)。

## 安全与资源限制

- 客户端边缘链路仅接受 TLS 1.3，ALPN 为 `realmmesh-edge/1`，采用服务端认证。
- Realm → Scene 内部链路采用独立服务 CA、双向 TLS 身份校验与 ALPN `realmmesh-scene/1`；HTTPS 服务边使用 `http/1.1`。
- QUIC：一个客户端双向流、零单向流、无 Datagram、无 0-RTT、无恢复、允许迁移。
- `Envelope` 最大 64KiB；每连接有待发送字节高水位。
- 握手 3 秒、空闲 30 秒、keepalive 关闭。
- Transport 提供凭据替换接口。`realm_mesh` 目前忽略 `SIGHUP`，运维更换证书仍需重启进程。
- libsodium 仅用于业务会话票据，不参与传输加密。

## 分层

`tools/browser-demo` 是面向开发者的浏览器演示入口。网页从本机 Node.js 进程加载，
用同源 WebSocket 传递玩家操作与显示状态。每个窗口对应一个 C++ 子进程，独占一份
Login Chain 与后续 Realm Session，使用 `game/client` 完成登录、选角和 Scene 操作。
窗口断开时回收子进程。该接口属于演示工具，Gateway、Realm、Scene 沿用既有协议。
启用本机注册时，兼容进程通过 Player Data Store 的仅插入接口开通开发账号，重名不覆盖凭据。浏览器不取得数据库连接信息；注册后的登录仍经过 Login Verifier。

浏览器显示玩家的已确认坐标及 Scene 可见成员。支持 `realmmesh-scene-v1` 的窗口在其他可见角色完成移动、进出分片时接收 WebSocket 变化提醒，再从自己的原生 Scene 会话读取状态。同一观察者合并尚未读取的提醒，一次只发送一个请求。网页在空闲后可以连续响应两次提醒，此后每 100 毫秒恢复一次提醒读取额度。空闲窗口定期校准。活动窗口到达五秒校准期限时，若本次移动已经取得 Realm 的有效确认，或观察方已收到当前分片的连续新事件，原生客户端先将确认坐标送给网页，再在同一会话读取完整场景状态。事件缺口、绑定失效或校准失败后的恢复均在交付下一份场景视图前完成。未协商该子协议的客户端继续使用请求应答。两个场景分片分别由持有独立 mTLS 身份的 Scene 实例承载。地图切换和 NPC 摆渡共用 Realm Session 的转场接口，目标分片完成激活后，浏览器原生客户端优先使用转场回执中与角色绑定、落点匹配的目标快照。回执未包含可用快照时沿用显式状态查询。演示桥接进程根据本次确认的分片和位置校验 NPC 互动距离。训练沿用 Realm 的动作序号与角色持久化规则。

Realm 在帧线程上维护双人队伍和邀请。选角后的客户端通过 `PartyCommand.GET` 登记接收队伍推送。接受、拒绝、撤回和离队都携带本次邀请的关系号，迟到的操作无法改变后续队伍。Realm 在处理动作时向操作方返回完整状态，同时向另一名角色推送其视角的完整状态。状态随角色会话存活，场景转移保留关系，Realm 重启后从独自状态开始。成队后，Realm 根据已激活的场景绑定向队友提供逻辑分片编号，浏览器按场景目录展示名称。玩家点击跨场景会合时，C++ 原生客户端先向 Realm 读取当前队伍，核对关系号与页面所见的目标分片，然后使用通常的场景转场流程到达该分片的入口。后续队友移动不会使角色再次转场。成队时 Realm 从双方当前角色生成各自的队友饰品状态。之后每次成功换装都以 MongoDB 写回的角色为准，饰品发生变化时向当前队友推送更新。即使队友位于另一分片或未进入经验榜，也能看到已确认的饰品。队伍解散时，队友场景和饰品信息一并清除。邀请得到原生客户端确认后，网页桥接进程唤醒已启用邀请提醒的受邀窗口。队友窗口打开「队伍」面板时可订阅换装提醒。桥接进程对照双方最近的 C++ 应答，确认两边仍处于同一队伍关系、穿戴者确已换装，并且队友还未看到新饰品后，提醒队友提前读取自己的 Realm 会话。连续换装可以合并。

Realm 按角色保存训练徽记。在 MongoDB 的同一次条件更新中，训练序号匹配才会保存新经验、推进序号并增加一枚徽记。旧角色缺少徽记字段时按零读取，第一次成功训练后写入数量。角色摘要和训练回包携带已保存的总数。浏览器据此在物品栏中显示该角色的徽记。Realm 在角色文档中保存饰品槽的 `training_token_equipped` 和 `star_chart_rubbing_equipped`。装备训练徽记要求至少持有一枚，装备星图拓片要求角色已交付书信。一次 MongoDB 条件更新核对角色归属和持有条件，同时佩戴所选物品并摘下另一件。摘下只作用于指定物品。旧记录缺少的标志按未佩戴读取，物品栏、角色摘要和经验榜据此显示当前饰品。

经验榜读取同一个 Realm 下已提交的角色经验，按经验降序、角色名升序取前 20 条。以 Realm、经验和名字建立的联合索引支持这次筛选和排序。同一次查询还会读取训练徽记与星图拓片的佩戴状态。每个浏览器会话缓存榜单两秒，本角色训练或换装确认后立即刷新。上榜角色的饰品改变时，桥接进程提醒已打开经验榜且上次榜单包含该角色的其他窗口。这些窗口通过各自的 C++ 客户端重读 MongoDB，因此不同场景的玩家也能看到换装结果。

营地补给兑换复用 Realm 的位置确认和角色存储。试玩启动器从场景目录读取林教官所在分片和坐标。角色须在该分片内且与林教官的曼哈顿距离不超过两格。兑换操作携带目标总数。MongoDB 在同一角色文档上校验归属、原有补给包数和可用徽记数，扣除两枚徽记并增加一个补给包。已佩戴训练徽记时还须保留一枚。两个请求同时提交同一目标只会扣除一次。

领取和交付营地书信走角色所在的 Realm Session。RealmScenes 将已激活会话的分片、确认坐标及绑定版本一同公布给帧线程。帧线程在交付移动回包时一并清除该指令的在途标记，使角色到达 NPC 后能立即互动。Realm 受理任务动作时检查角色的当前位置与目标 NPC 的曼哈顿距离，场景指令在途时无法领取或交付。角色存储按账号、Realm、角色和原阶段做条件更新。角色文档的 `expedition_letter_stage` 依次从未领取变为携信、已交付。背包根据这个字段显示书信或拓片，因此重试、断线或角色重新载入都不会多发奖励。旧角色缺省为未领取。

试玩启动器通过 `realm_mesh --tick-rate 60` 为主拓扑和第二个 Scene 分片设置约 16.7 毫秒的宿主帧周期。同一进程的服务共用这个周期。一次移动仍由 Scene 判定，Realm 等待 MongoDB 持久提交并取得 Scene 的确认后才给客户端回包。缩短帧周期可减少消息等待下一次服务调度的时间。

依赖方向与 framework 的严格判据见 [ADR-0014](adr/0014-four-layer-dependency-direction.md)，新功能的归属查 [code-layout](agents/code-layout.md)。四处倒挂已按 ADR 五步全部移除，`layering_guard_test` 不再带白名单：任何反向依赖都直接失败。

- `framework/network`：QUIC、TLS/TCP、长度帧、客户端竞速策略、自研 HTTPS 服务边。
- `framework/edge`：与游戏无关的边缘连接运行时，目标 `RealmMesh::Edge`，命名空间 `realm::edge`。`EdgeRuntime` 独占 I/O 线程与有界事件/命令队列，按 `TransportConfig` 创建 QUIC 与 TLS/TCP 接入；`EdgeConnectionTable` 记录 Edge Connection 的 pending/established 阶段与主通道；`EdgeSourceNormalizer` 做来源地址归一化（直连 peer、可信代理 CIDR、`X-Forwarded-For`/`Forwarded`）；`EdgeRuntimeOptions` 是队列容量与 I/O 节拍。终结（accept 失败、decline、close、对端断开）对每条连接恰好发布一次 `ConnectionClosed`。网关与 Realm 都跑在它上面（ADR-0014 第 3 步）。
- `game/gateway`：Gateway Login Pipeline、凭据入口、准入、账号拉取、单次消费存储、`GatewayConfig`，把 `EdgeRuntime` 接到登录管线的 Primary Transport 适配（`EdgeRuntimePrimaryTransport`，含 `send_handoff`），以及 Gateway 服务模块（`gateway_module.hpp`：`load_gateway_config`、`make_gateway_module`）与业务帧 `GatewayFrame`（每帧解析当前 Realm 端点、驱动一次登录管线并上报额度）。
- `game/login_verify`：登录健全服(账号认定、身份 Token 签发、JWKS)。
- `game/queue`：排队调度服(号牌签发、放行阀门、etcd 原子发号映射/快照与额度存取)。
- `game/realm`：Realm Session 表(选角/游戏中阶段、同账号新会话顶替旧会话)、角色名规则、`realm` 配置节与
  Lua 训练规则，以及 Realm 服务模块（`realm_module.hpp`：`load_realm_config`、`make_realm_module`）与业务帧
  `RealmFrame`（EnterRealm 票据兑换、心跳、把已入场会话的消息转交 `RealmSessions`、上报 `conn_free`）。
  `RealmConfig` 自带根表的 `max_events_per_frame` 与 `player_data`，不依赖 `game/gateway`。
- `game/scene`：独立 Scene 服务模块、单分片 `SceneShard` 与内部协议处理；判定场景指令，持有已激活成员的可见状态，由 Realm 持久确认后推进。
- `game/common`：Envelope 编解码、业务票据，以及账号/角色权威数据边界与 MongoDB 实现。
- `framework/cluster`：多协议端点注册与发现。
- `framework/observability` 与 `framework/scheduler`：结构化日志管道与领域指标注册表 `MetricsRegistry`（counter/gauge/histogram 的 Prometheus 文本渲染，输出按名与标签确定排序）。histogram 缺省用 0.005~10s 默认桶，`histogram_buckets(name, {…})` 在该名首次观测前按指标名注册自定义桶；`ScopedTimer` 在析构时把作用域耗时（秒）记入 histogram，只用于业务关键边界。`FrameScheduler` 按固定 tick 率驱动主循环，测量每帧回调的实际工作耗时（不含帧间睡眠），经 `set_frame_observer` 交给装配方，自身不依赖指标库（ADR-0014）。`realm_mesh` 把它转给 `MeshHost::record_frame`，每个 `ServiceHost` 在自己的 `/metrics` 发布 `frame_work_duration_seconds`（0.1ms~250ms 桶）、`frame_overrun_total`（工作耗时超过帧周期的帧数，从 0 起发布）与 `frame_budget_seconds`，并用 `ScopedTimer` 记本服务模块 tick 的 `service_tick_duration_seconds`。模式 1 多服务共用一个主循环时，各服务的帧耗时与超帧相同，服务 tick 耗时区分各自份额。Realm 与 Scene 仪表盘按 `realmmesh_service_ready{service_name}` 关联 instance 展示帧耗时 P50/P99 与超帧。
- `game/client`：客户端登录链路（七态状态机、分档轮询、两段竞速）与其 HTTPS/网关/业务服生产传输绑定，目标 `RealmMesh::GameClient`，命名空间 `realm::game::client`。它是共享领域层的客户端库，服务层不依赖它，只有装配层与测试链接。外部通过经验证的 `LoginRun` 选择 Verify、Tickets、Poll、Gateway、GatewaySoak 或 Full 停止点；Gateway/Realm 连接由 move-only RAII Session 独占，只有 Full 成功会把已入场 Realm Session 转移给调用方。
- `tools/loadgen`：负载调度、报告与 Login Chain 的配置/指标适配层。所有目标都转换为同一个 `LoginRun` 并执行 `game::client::LoginChain`；`gateway_soak` 负责保持 Gateway Session 水位，`full` 继续兑换 Realm Session，报告单列 Realm 拨号与入场的成功、失败和延迟。Full 默认在入场后发送一次 1105/1106 心跳并关闭会话。[本地分片模式](../tools/loadgen/README.md)可分配连续账号区间，登录工作线程将通过首次心跳的 Realm Session 移交主线程，主线程在后续登录及共同保持窗口内串行驱动有截止的心跳。报告分别记录入场与入场后的心跳失败。Linux CI 由 `scripts/run-linux-login-acceptance.sh` 汇总真实 QUIC、TLS/TCP 降级、四进程恢复与 M1–M4 缩减负载证据并上传报告；报告明确区分 CI 回归基线与专用机器上的 10 万/百万容量目标。CLI 的旧拼法 `all` 只在解析边界映射为 `GatewaySoak`，代码库中没有第二套登录状态机或新旧路径开关。
- `tools/build-bench`：构建优化的测量工具（编译/链接 launcher 与场景驱动脚本），只在测量时使用，不进 CMake 构建；结果见 [build-optimization-results](research/build-optimization-results.md)。
- `framework/service_host`：把服务名、分层配置与集群接线装配成一个可运行服务（ADR-0014 第 4 步，[#152](https://github.com/lvivvde/RealmMesh/issues/152)）。`LayeredConfigLoader::load` 合并 `common/*.lua` 与 `services/<name>.lua`，只把宿主级节段（服务发现、日志，`HostConfig`）与接入面节段（transports、runtime、ingress_source，`edge::EdgeConfig`）解析成配置值，返回只可移动的 `LayeredConfig`；服务专属节段留在合并根表里，由各服务模块经 `layered_config_lua.hpp` 自行解析。`ServiceHost` 不认识具体服务：按服务名在进程入口传入的 `ServiceModuleRegistry` 里查 `ServiceModuleRegistration`（工厂、可选依赖服务、模式 2 是否等依赖），未注册的名字在构造期抛错；它负责日志与指标、发现注册、依赖端点解析与额度上报器的装配，业务体是 `ServiceModule`（start/stop/tick 与 started/stopped/ready/budget_policy 等生命周期钩子）。监听边协议的服务派生自 `EdgeServiceModule`，由它持有 `edge::EdgeRuntime`。本目录不依赖任何 `game/*`，[宿主注册表](../apps/mesh_host/service_modules.cpp)中的服务模块都在各自服务目录（ADR-0014 第 5 步）。`load_topology`（`startup_topology.hpp`）读取 `main.config` 的 `services` 表，返回 `ServiceSpec` 列表，Lua 只在其实现 `startup_topology_lua.cpp` 里（[#127](https://github.com/lvivvde/RealmMesh/issues/127)）。
- 配置头分两种（[#126](https://github.com/lvivvde/RealmMesh/issues/126)）：各模块的普通配置头（`player_data_config.hpp`、`gateway_config.hpp`、`login_verify_config.hpp`、`queue_config.hpp`、`realm_config.hpp`）只声明配置值，不经 include 传递 sol2；已合并 Lua 根表的解析入口是同目录的 `*_config_lua.hpp`（`parse_*_config`，只含 `<sol/forward.hpp>`），只由解析实现、服务模块的装载入口（`load_gateway_config`、`load_realm_config`、`load_login_verify_config`、`load_queue_config`）与解析测试显式包含，包含方自行链接 `RealmMesh::Scripting`。Lua 运行时与合并根表由 `LayeredConfig` 私有持有，公共头 `layered_config.hpp` 不带 sol2，越出模块装载入口的只有配置值。`training_rule.hpp` 只前置声明 `LuaRuntime`，Lua 调用与析构都在 `training_rule.cpp`，`realm_game_realm` 对 `realm_scripting` 为 PRIVATE（#127）。`config_headers_test` 在编译期守住这条边界。
- 边缘运行时的头分层（[#128](https://github.com/lvivvde/RealmMesh/issues/128)）：`edge_event.hpp` 声明 `EdgeEvent`/`EdgeEventKind`，`edge_runtime_options.hpp` 声明运行时参数 `EdgeRuntimeOptions`，`gateway_config.hpp` 声明网关启动配置 `GatewayConfig`，它们都不带 runtime 的私有队列、线程与锁布局；`edge_runtime.hpp` 只留 `EdgeRuntime` 本身（及 `QueueResult`、`EdgeRuntimeStats`），由真正构造或驱动 runtime 的代码包含。`gateway_primary_transport.hpp` 只包含事件头并前置声明 `edge::EdgeRuntime`，完整定义留在 `gateway_primary_transport.cpp`；登录管线与准入经它同样不带 runtime。`layered_config.hpp`、`service_module.hpp`、`edge_service_module.hpp` 与 `service_host.hpp` 同样只前置声明 `edge::EdgeRuntime`，只消费配置值的服务与测试不随 runtime 布局重编。未做 runtime PIMPL，未新增虚接口；`EdgeRuntime::stop()`（IO 线程 request_stop 后 join）与 ServiceHost 的销毁顺序不变。`gateway_headers_test` 与 `config_headers_test` 在编译期断言这些头拿不到完整的 `EdgeRuntime`。
- 网关入口拆成两半（ADR-0014 第 2、3 步，[#152](https://github.com/lvivvde/RealmMesh/issues/152)）：与游戏无关的来源地址归一化在 `framework/edge` 的 `edge_source_address.hpp`（`EdgeSourceConfig`/`EdgeSourceNormalizer`）；`game/gateway` 的 `gateway_credential_ingress.hpp` 是登录管线解码 `EdgeAttach` 前的凭据入口（`GatewayCredentialIngress`：信封与 JWS 结构上限、来源令牌桶、验签额度），依赖 `game/common` 的边缘协议。`EdgeRuntime` 只按传输配置、运行时参数与来源地址配置构造，不认识 `GatewayConfig`；`EdgeServiceModule` 从 `LayeredConfig::edge()` 取出这三项交给它，Gateway 登录额度 `conn_capacity` 也取自接入面启用传输的 `max_sessions` 之和。
- `apps/mesh_host`：`realm_mesh` 单一入口，以 `--service` 区分服务与信号处理；拓扑经 `load_topology` 取得，入口本身不链接 Lua。`realm_mesh_modules`（`service_modules.hpp` 的 `game_service_modules()`）是唯一知道全部服务的地方：把 gateway（依赖 realm，模式 2 等待其可连）、realm（可选依赖 scene，不等待其就绪）、scene、chat、friend、login_verify 与 queue（后五者无启动依赖）的模块工厂注册进 `ServiceModuleRegistry`，交给 `MeshHost`。

## 开发服务组的监督与停止（#143）

`scripts/dev-services.sh` 的后台 Supervisor 按 `Realm → Gateway` 启动并等待就绪，
启动失败或运行中任一服务退出时按 `Gateway → Realm` 收尾。
Supervisor 的管理进程仅接收 INT/TERM、记录停止请求并等待工作进程；启动、就绪探测、
进程巡检和服务回收由无信号 trap 的工作进程执行。停止请求经本地
`.runtime/supervisor.shutdown` 文件在就绪等待或巡检的安全点生效，管理进程回收工作进程后
删除停止文件。重复停止信号在收尾期间被忽略；已排队的信号仍可能中断下一次 wait，
因此管理进程在 worker 存活时继续等待，保持停止文件直至真正回收（#129）。

这避免了 Bash 5.2 在命令替换解析期间运行 trap 所触发的解析器重入；
就绪等待中停止也会回收已经启动的服务。
脚本集成测试核对停止顺序、解析错误、管理与工作进程退出及 PID/状态文件清理，
夹具自带的 etcd 与 MongoDB 由测试回收。复现与平台验证见
[诊断记录](research/dev-services-signal-stop.md)。

完整测试构建还生成独立的 `realmmesh_mongodb_fixture`（#119），使用既有 C 驱动
初始化真实本地 `rs0` 并确认可写 Primary。使用 `MongodProcess` 的集成目标显式依赖它，
DevServices 的 CTest 环境传入其路径；驱动生命周期留在辅助进程，数据回读仍用
真实 `mongosh`。CTest 夹具依赖准备并共享一个真实副本集，每个 GTest 用例与
DevServices 用例使用独立数据库；各测试回收自己的服务，守护进程在 CTest 正常结束
或异常退出时回收副本集与临时数据。公开默认构造和独立运行继续自启实例。
边界契约及截止时间见 [tests/README](../tests/README.md#mongodb-夹具初始化119)。

## 未实现的服务与模块

目录树只反映已实现代码:规划中的服务与模块不预先创建空目录(理由见
[ADR-0003](adr/0003-lean-tree-no-speculative-placeholders.md))。必做承诺以
[README 路线图](../README.md#必做路线图)为准；本节记录当前实现身份，上文记录目标拓扑。
新增服务时按实际入口按需创建目录与对应 `CMakeLists.txt`，不预留空骨架。

`realm::cluster::ServiceType` 是开放字符串(ADR-0014 第 4 步),框架只用
`is_valid_service_type` 校验字符集 `[a-z0-9_]`,不枚举具体服务;服务名即服务类型线名。
已实现身份的权威列表是进程入口 `apps/mesh_host` 的 `game_service_modules()` 注册表,
当前 7 个。默认配置启动四个登录服务，Scene、Chat 与 Friend 按需启用。

| 服务名(线名) | 模块 | 状态 |
|---|---|---|
| `gateway` | `game/gateway` 的 `make_gateway_module` | 已接线,Gateway 入口,端口 8000,QUIC 优先 |
| `realm` | `game/realm` 的 `make_realm_module` | 已接线,端口 7100 |
| `login_verify` | `game/login_verify` 的 `make_login_verify_module` | 已接线,HTTPS 服务边(端口见服务配置) |
| `queue` | `game/queue` 的 `make_queue_module` | 已接线,HTTPS 服务边,排队调度(端口见服务配置) |
| `scene` | `game/scene` 的 `make_scene_module` | 已接线,独立 mTLS 内部服务,静态或动态分片 |
| `friend` | `game/friend` 的 `make_friend_module` | 独立 mTLS 服务，管理好友申请队列、好友名单、黑名单和在线租约 |
| `chat` | `game/chat` 的 `make_chat_module` | 独立mTLS服务/频道排序者；Realm异步接线、双承载与C5故障矩阵已实现 |

旧 Login 链路(身份 `login`、端口 7000,以及登录票据与网关重入消息)已整体退役,
线名 `login` 永不复用。

`gateway` 与 `realm` 没有独立的传输 runtime:两者的 `EdgeServiceModule` 各自持有
`framework/edge` 的 `edge::EdgeRuntime`,每帧由本服务的业务帧 drain 事件。Gateway 的登录
职责由单一 Gateway Login Pipeline 承载,`GatewayFrame` 只解析 Realm 端点、驱动管线并
上报额度;Realm 的入场兑换在 `RealmFrame`,兑换后的业务消息转交 `RealmSessions`。
`login_verify` 与 `queue` 是第二种服务形态:独立业务库,走 HTTPS 请求循环,
不经 EdgeRuntime 管线。Chat直接拥有独立非阻塞TLS Transport。各服务的 `ServiceModule` 都在各自服务目录内,
`framework/service_host` 不链接任何 `game/*`。

不预先登记未实现的服务身份:新服务进入实现时才在 `game_service_modules()` 注册模块
(此前 `ServiceType` 枚举曾预留 6 个未实现身份,已按 ADR-0003 移除,枚举本身在
ADR-0014 第 4 步改为字符串)。`realm_mesh --service` 只接受已注册的服务名。

Framework 侧同样按需新建。`base`、`memory`、`rpc`、`serialization`、`storage` 这几个名字
曾被空目录预留,但代码与文档都没有定义它们的职责;需要时从第一个真实用例开始设计,
不预设分层。


S5 的 SceneFaultJourneyTest 在生产入口组、Realm、Scene A/B 上组合 MongoDB 进程暂停、
承载进程 SIGKILL、目标故障后的排空截止/同名重启/新尝试，以及慢通知消费者溢出后重新入场。
Mongo 故障注入只使用独占副本集；S2–S4 的真实后端与 mTLS 替身边界用例全部保留。夹具等待
业务新 incarnation/承载版本，不以端口打开或实例名相同冒充重建完成。服务子进程优雅退出有
截止，必要时 KILL 并 waitpid 回收；每例核对其监听端口关闭，独占 MongoDB 另行回收核对。
服务端慢端另以真实 TLS 接收窗口压满出站缓冲，核对拒绝日志、服务端绑定撤销与恢复；
TLS 写重试保持原长度，缓冲重分配仅改变地址，不改变待重试字节。核心拒绝计数即使为零也
显式发布。统一报告要求进入/移动/转场的结果与延迟样本及核心/排空指标；缺项、
跳过、失败或源码中途变化均返回非零。三次验收独立保存，不覆盖失败证据。

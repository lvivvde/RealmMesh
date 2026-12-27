# RealmMesh 边缘协议

## 传输帧

QUIC 与 TLS/TCP 共享同一业务帧格式：

```text
[4-byte big-endian payload length][Protobuf Envelope]
```

QUIC 在一个客户端发起的长期可靠双向流上承载该字节流；不使用 QUIC Datagram 或
一消息一流。载荷上限为 64KiB。传输握手必须协商 TLS 1.3 和 ALPN
`realmmesh-edge/1`，0-RTT 数据一律不接受。

`Envelope` 字段：

| 字段 | 用途 |
|---|---|
| `protocol_version` | 当前为 `1` |
| `message_id` | payload 的消息类型 |
| `request_id` | 请求/响应关联 ID，通知可为 `0` |
| `payload` | 具体 Protobuf 消息 |

本机双人演示通过回环 WebSocket 把网页操作送到兼容进程。兼容进程使用 HTTPS 登录和排队，再通过 TLS/TCP 向 Gateway 与 Realm 收发上述业务帧。每个窗口独立建立会话。[演示规格](specs/2026-11-18-browser-mmo-demo.md)

协商 `realmmesh-scene-v1` 的网页收到 `{"sceneChanged":true}` 后，可以在下一次 `state` 请求中附上 `"waitForSceneChange":true`。兼容进程若已有完整快照，可为第一条 Scene 推送等待最多 60 毫秒，推送已到时立即处理。若周期校准已到期，兼容进程先短暂检查当前分片的连续新事件。取得新事件时先返回更新后的视图，再在同一会话读取完整快照供后续请求使用。缺少新事件或需要恢复时，先同步读取快照。省略该字段的普通 `state` 请求沿用短轮询。所有成员坐标来自请求方自己的 Scene 会话。

同一 WebSocket 子协议支持在 `select` 请求中显式传入 `"partyHints":true`。选角成功后，受邀窗口可收到 `{"partyChanged":true}`。桥接进程只在原生邀请应答确认目标角色后发出此提醒。网页通过自己的普通 `state` 请求读取 Realm 的组队推送，取得邀请人和关系号。省略该选项的窗口仍可通过原有刷新流程查看邀请。

网页查看队伍时，可在游戏请求上附带 `"partyAccessoryHints":true`。同队角色换装确认后，查看队伍的窗口可收到 `{"partyAccessoryChanged":true}`。提醒只要求提前读取，实际的饰品和队伍关系均来自观察者自己的 C++ 应答。旧版网页继续定时读取。

网页打开经验榜时，通过同一子协议在游戏请求上附带 `"rankHints":true`。上榜角色换装获确认且公开饰品确有变化时，符合条件的观察窗口会收到 `{"leaderboardChanged":true}`。提醒只表示榜单可能过期。窗口通过自己的下一条游戏请求读取最新榜单，已发出的请求仍等待各自的完整应答。旧版网页继续按原有周期刷新。

网页通过本机 WebSocket 发送一次会合请求，例如 `{"op":"meetParty","relationId":"17","peerSceneId":"2"}`。两个编号均为非零的十进制字符串。原生客户端通过当前 Realm Session 的 `PartyCommand.GET` 核对队伍与队友所在分片，并使用 `TransferScene` 前往目标入口。关系或目标已变化时返回错误，网页重新读取状态。

## 端点候选

`ServiceEndpoint` 包含：

| 字段 | 说明 |
|---|---|
| `protocol` | `QUIC` 或 `TLS_TCP` |
| `address` | 必须参与证书 DNS/SNI 校验的主机名 |
| `port` | 端口；Gateway 两种协议使用同一数字 |
| `priority` | 数字越小优先级越高 |

`EnterRealmGranted.realm_endpoints` 是候选列表。
客户端不得把证书或 ALPN 错误解释为“网络不支持 QUIC”。

## 消息 ID

| ID | 方向 | 消息 |
|---:|---|---|
| 1105 | C2S | `HeartbeatRequest` |
| 1106 | S2C | `HeartbeatResponse` |
| 1301 | C2S | `EdgeAttach` |
| 1302 | S2C | `EdgeAttachAccepted` |
| 1303 | S2C | `EnterRealmGranted` |
| 1304 | C2S | `EnterRealm` |
| 1305 | S2C | `EnterRealmAccepted` |
| 1401 | C2S | `ListCharacters` |
| 1402 | S2C | `CharacterList` |
| 1403 | C2S | `CreateCharacter` |
| 1404 | S2C | `CharacterCreated` |
| 1405 | C2S | `SelectCharacter` |
| 1406 | S2C | `CharacterSelected` |
| 1407 | C2S | `Train` |
| 1408 | S2C | `TrainResult` |
| 1409 | S2C | `RealmSessionDisplaced` |
| 1410 | C2S | `ExpeditionLetterRequest` |
| 1411 | S2C | `ExpeditionLetterResult` |
| 1412 | C2S | `SetTrainingTokenEquipped` |
| 1413 | S2C | `TrainingTokenEquipmentResult` |
| 1414 | C2S | `PartyCommand` |
| 1415 | S2C | `PartyState`，指令应答 |
| 1416 | S2C | `PartyChanged`，使用 `PartyState` 载荷推送，`request_id = 0` |
| 1417 | C2S | `SetStarChartRubbingEquipped` |
| 1418 | S2C | `StarChartRubbingEquipmentResult` |
| 1419 | C2S | `RedeemCampSupply` |
| 1420 | S2C | `CampSupplyRedeemed` |
| 1501 | C2S | `EnterScene`（已接线） |
| 1502 | S2C | `SceneCommandResult` |
| 1503 | C2S | `MoveInScene`（已接线） |
| 1504 | C2S | `GetSceneState`（已接线） |
| 1505 | S2C | `SceneState` |
| 1506 | S2C | `SceneEvent` |
| 1507 | C2S | `TransferScene`（已接线） |
| 1508 | S2C | `SceneUnavailable` |
| 1701 | C2S | `GetChatState`（C1编解码，C3已接线） |
| 1702 | S2C | `ChatState` |
| 1703 | C2S | `SendChat`（C1编解码，C3已接线） |
| 1704 | S2C | `ChatSendResult` |
| 1705 | S2C | `ChatMessage`（通知） |
| 1706 | S2C | `ChatUnavailable`（通知） |
| 1801 | Realm→Chat | `ChatInternalRequest`（仅内部线，C2独立监听） |
| 1802 | Chat→Realm | `ChatInternalReply`（仅内部线，C2独立监听） |
| 1803 | Chat→Realm | `ChatInternalPush`（仅内部线，C2独立监听） |
| 1901 | Realm→Friend | `FriendRequest`（仅内部 mTLS） |
| 1902 | Friend→Realm | `FriendReply`（仅内部 mTLS） |
| 1911 | C2S | [`FriendCommand`](#好友玩家协议) |
| 1912 | S2C | [`FriendCommandResult`](#好友玩家协议) |
| 1913 | S2C | [`FriendNotice`](#好友玩家协议)，仅订阅后，关联号为 0 |
| 1999 | S2C | `EdgeError` |

1101–1305 定义在 `edge/v1/edge.proto`，1401–1418 定义在 `realm/v1/realm.proto`。两者共用
`common/v1/Envelope`（协议版本不变）与 1999 `EdgeError`。

已退役的 ID（1001、1002、1101、1102、1103、1104、1201、1202）永久作废、不得复用：
`envelope.message_id` 落在这组编号上时，接收方按未知消息拒绝。

客户端在 Realm 入场受理（`EnterRealmAccepted`）后每 10 秒发送一次
`HeartbeatRequest`，服务端使用相同的 `request_id` 返回 `HeartbeatResponse`；
心跳在选角与游戏中两个阶段都受理、不改变阶段，连接断开时停止心跳。心跳用于刷新 Realm 的应用层连接活动时间，不能用 TCP
KeepAlive 代替。Gateway 会话不承载心跳：attach 受理后网关只负责下发直连凭证。

Gateway 的两个传输可以并行进行安全握手，但只有竞速胜出的连接可以发送
`EdgeAttach`。Admission Grant 由网关按 `identity_jti` 在一个 deployment 内单次消费，
后到连接不得重发；`EnterRealm` 直连凭证在 Realm 单次兑换，重复提交按重放拒绝。

## etcd 传输与入场计数

服务发现的 `endpoint` 与 Queue 的 `etcd_endpoint` 可指定 `https://`。进程分别从
`REALMMESH_ETCD_CA_FILE`、`REALMMESH_ETCD_CERTIFICATE_FILE` 和
`REALMMESH_ETCD_PRIVATE_KEY_FILE` 加载信任根、客户端证书和对应私钥。
验证服务端证书链及地址。配置不全、握手失败或校验失败时请求失败，不回退到明文。
HTTPS 使用可复用的 HTTP/1.1 连接和 `Expect: 100-continue`。跨虚拟机夹具对成员间 Raft 连接使用另一套双向 TLS 身份。

Gateway 通过 etcd v3 JSON API 提交已预留的 Admission Grant。正常提交在一笔
`/v3/kv/txn` 内比较同一键的 `VALUE` 和 `LEASE`，匹配时用原租约写入已消费记录，
冲突时在失败分支执行 `requestRange`。客户端和服务间的凭据、消息号与存储键格式保持不变。
预留的租约 ID 只在进程内传递。旧调用缺少租约 ID 时仍先读取当前记录，按 `MOD` 条件写入。

实例键 `/realmmesh/services/<service>/<instance_id>` 和对应的
`/realmmesh/budgets/service/<service>/<instance_id>/budget` 在续约事务中一起绑定新租约。
单独更新额度时以实例键的 `LEASE` 为条件。续约结果未知时用无写入的比较事务核对新租约，
候选不匹配时用 `/v3/lease/timetolive` 查询它是否已过期。入场验收用只读事务
在同一 revision 检查 Gateway 和 Realm 的两对键。

入场压测沿用下述玩家协议。Gateway 发送队列接受 Handoff 命令后，
`edge_handoffs_total` 增加一次。只有 Realm 兑换票据并建立会话才增加
`realm_entries_total`。Realm 收到且能解码的已认证心跳请求计入
`realm_heartbeats_total`，客户端另行统计实际收到的响应。`realm_sessions_active`
按在线账号计数。这些观测值只通过内网指标端点提供，玩家消息没有新增字段。

## 凭据链与网关 attach

接入链每个阶段使用一种凭据，各自独立签发与验签（[ADR-0009](adr/0009-identity-bound-admission-grant.md)；
完整协议与验收条件见 [Security Spec #79](https://github.com/lvivvde/RealmMesh/issues/79)）：

```text
身份 Token → 排队号牌 → Admission Grant → EnterRealm 票据
```

| 凭据 | 签发方 | 职责 | 消费方与次数 |
|---|---|---|---|
| 身份 Token | `login_verify` | 一次登录尝试的身份（`account_id` 与 `jti`） | 排队服查号、网关校验；不单独构成准入 |
| 排队号牌 | `queue` | 位次查询与断线找回（`aud=realmmesh-queue`、`purpose=queue-position`） | 排队服查号，可重复使用；网关不接受 |
| Admission Grant | `queue` | 放行后的准入（`aud=realmmesh-gateway`、`purpose=gateway-admission`，绑定 `identity_jti`、来源号值与 `deployment_id`） | 网关按 `identity_jti` 在 deployment 内单次消费 |
| EnterRealm 票据 | `gateway` | 业务服直连兑换 | Realm 单次兑换 |

`EdgeAttach`（1301）提交 `identity_token` 与 `admission_grant`。校验通过后网关返回
`EdgeAttachAccepted`（1302），随后以 `EnterRealmGranted`（1303）下发 EnterRealm 票据与
`ServiceEndpoint` 候选列表。拒绝时返回 `EdgeError`：`1001` 凭据无效（含 Grant 的签名、
绑定、deployment、时效与已消费），`1004` 网关满额拒绝 attach，`1005` 准入处理中，`1006` 准入
存储不可用，`1007` 账号不具备准入资格（封禁或白名单外；没有角色不再拒绝，选角在 Realm 里完成），`1008` 玩家数据暂
不可用（网关拉取重试耗尽，带 `retry_after_seconds`），`429` 限流（带 `retry_after_seconds`）。
`1005`/`1006`/`429` 在 Grant 仍有效时可重试同一凭据链；`1001` 必须重新走登录链；`1007`
是终态，客户端结束登录链、不重试；`1008` 时 Grant 已消费，客户端按 `retry_after_seconds`
（上限 5 秒）退避后从 Login Verifier 重新开始。

参考客户端在每次连接 Gateway 前、连接成功后发送 Attach 前都检查登录总时限和
Admission Grant 的剩余窗口。服务端要求等待时按提示退避，最多等待 5 秒，且不越过登录总时限。
连续发生可重试的 Attach 失败时，未收到等待建议的尝试按失败序号使用本地退避。
默认依次等待 200、400、800、1600 毫秒，之后保持 1600 毫秒。收到有效建议的尝试也计入连续失败次数。
成功 Attach、拨号失败或重新进入连接 Gateway 阶段会重置该序列。
本地等待最多持续到 Grant 到期。服务端给出等待建议时，即使 Grant 先到期也按上述上限等完。
等待结束或拨号返回时，若 Grant 已到期且仍有登录时间，回到 Login Verifier。总时限到期后停止重试。

EnterRealm 票据只绑定账号与 Realm，不再携带角色。Realm 处理 `EnterRealm`（1304）时只
验票并单次兑换、不读玩家数据；票据无效或已兑换回 `3002` 并断开。兑换成功后 Realm
Session 进入选角阶段。

## Realm Session 业务

Realm Session 只有两个阶段，单向推进：**选角**（`ListCharacters` / `CreateCharacter` /
`SelectCharacter`）→ 选定角色后进入**游戏中**（如训练、送信、穿戴饰品和组队）。请求按会话串行处理，回包回显
请求的 `request_id`。通用拒绝使用 `EdgeError`（1999），除下表注明外会话保持可用。[好友操作](#好友玩家协议)独立执行，业务状态随 1912 回复。

| 消息 | 成功回包 | 规则 |
|---|---|---|
| `ListCharacters` | `CharacterList`：本账号在本 Realm 的角色与 `last_selected_character_id`（0 表示从未选过） | 仅选角阶段 |
| `CreateCharacter{name}` | `CharacterCreated`：新角色经验 0、等级 1、训练徽记 0 | 名字为 1–16 个 Unicode 码点、首尾无空白、无控制字符；名字在本 Realm 内唯一；每账号每 Realm 至多 3 个角色 |
| `SelectCharacter{character_id}` | `CharacterSelected`：角色当前状态与已确认的 `training_seq` | 角色须归属本账号与本 Realm；成功即记为上次选择并进入游戏中 |
| `Train{seq}` | `TrainResult{character_id, exp, level, seq, replayed, training_tokens}` | 仅游戏中；`seq == training_seq + 1` 执行一次训练并持久化；`seq == training_seq` 不重复执行，回当前状态且 `replayed = true`；其他序号拒绝 |
| `ExpeditionLetterRequest{action}` | `ExpeditionLetterResult{character}` | 仅游戏中。1 为领取，2 为交付。Realm 要求角色已在目标 NPC 的分片内激活，且确认位置距其最多两格（曼哈顿距离）。 |
| `SetTrainingTokenEquipped{equipped}` | `TrainingTokenEquipmentResult{character}` | 仅游戏中。显式传 `true` 穿戴训练徽记，传 `false` 摘下。穿戴要求当前角色至少持有一枚，重复设置同一状态仍返回当前摘要。 |
| `SetStarChartRubbingEquipped{equipped}` | `StarChartRubbingEquipmentResult{character}` | 仅游戏中。显式传 `true` 佩戴已取得的拓片，传 `false` 摘下。重复设置返回当前角色摘要。 |
| `RedeemCampSupply{target_count}` | `CampSupplyRedeemed{character}` | 在林教官处用两枚未佩戴的徽记兑换一个营地补给包。目标为本角色兑换后的补给包总数。 |

`CharacterSummary.supply_packs`（字段 9，uint64）记录已持有的补给包数量，旧角色缺省为零。首次兑换传 1，此后每次传上一次确认数量加 1。在可兑换的位置重发已完成的当前目标，会返回当前角色摘要。跳过、回退或传 0 会被拒绝。遇到 `3010` 且写入结果不确定时，可携原目标重试。

`PartyCommand` 仅在选角后受理。双方先各发一次 `GET` 读取当前状态并订阅推送。`INVITE` 只携带非零的 `target_character_id`，目标须为本 Realm 上另一名已订阅、未参与邀请或队伍的在线角色。受邀者可 `ACCEPT` 或 `DECLINE`，邀请者可 `CANCEL`，成队后任一方可 `LEAVE`。这四种操作只携带当前非零的 `relation_id`。`GET` 不带目标或关系号。编号在线格式中为 uint64。

1415 回显请求号。1416 在对方改变关系或结束会话时送达，载荷同样是接收方的完整状态。`SOLO` 的关系号和对端角色号均为 0。`OUTGOING`、`INCOMING` 和 `GROUPED` 携带关系号、对端角色号及名字。每次新邀请分配新关系号，接受时保留此号。转场保留队伍，断开或顶替角色会话会撤销邀请或解散队伍。

`PartyState.peer_shard_id`（字段 5，uint64）表示队友已激活的场景分片。只有 `GROUPED` 可以携带非零值。分片暂时无法确认时字段为 0，旧版本未发送该字段时也按 0 处理。Realm 以当前队伍关系号向另一名成员推送场景变化；同一分片内移动沿用已有的场景同步。

`CharacterSummary.training_token_equipped`（字段 7）和 `star_chart_rubbing_equipped`（字段 8）分别表示训练徽记和星图拓片的佩戴状态。缺省值均为 `false`。角色一次只佩戴一件。佩戴会替换原饰品，摘下指定物品会保留另一件的状态。

`PartyState.peer_accessory`（字段 6）表示已成队队友当前佩戴的饰品。枚举值 1 表示空槽，2 表示训练徽记，3 表示星图拓片。缺省值 0 表示服务端未提供此信息。邀请期间及独自状态均省略该字段。Realm 在接受邀请时填入双方各自看到的状态，换装确认并改变饰品后通过 `PartyChanged` 向当前队友发送新的完整状态。

`CharacterSummary.expedition_letter_stage`（字段 6）在创建、列表、选角和送信确认中表示未领取（0）、携信（1）或已交付（2）。旧版摘要缺省为 0。同一角色在正确地点重复提交已完成的动作，返回当前阶段。处于阶段 1 的背包中有一封营地书信，阶段 2 的背包中有一张星图拓片。

创建、列表和选择角色的 `CharacterSummary.training_tokens`（字段 5）与训练回包的
`TrainResult.training_tokens`（字段 6）均为该角色当前的训练徽记总数。每次成功提交新训练，
徽记随经验和序号一并增加 1 枚。重放返回已确认的总数，拒绝训练时数量保持原值。
旧版回包缺少该字段时，新客户端按 proto3 默认值 0 读取。

训练规则由 Realm 启动时从 `realm.training_rule_file` 加载的 Lua 模块给出（默认
`configs/services/realm/training.lua`：每次 +10 经验，等级 = `exp / 100 + 1`，10 级即经验
900 封顶），加载失败或以经验 0 试调时返回值形状不对即启动失败，不热更。

| 错误码 | 含义 |
|---|---|
| `2002` | 未兑换票据就发送业务消息 |
| `3003` | 阶段错位：选角阶段训练，或游戏中再列表/建角/选角 |
| `3004` | 角色名不合法 |
| `3005` | 角色名已被占用 |
| `3006` | 本账号角色数已达上限 |
| `3007` | 角色不存在，或不属于本账号或本 Realm |
| `3008` | 角色已满级 |
| `3009` | 训练序号非法（既不是 `training_seq + 1` 也不是 `training_seq`） |
| `3010` | 玩家数据源不可用，或训练规则执行出错；持久提交结果可能不确定。建角先按原名字查询，选角仍可重选原角色，训练按原序号重试 |
| `3011` | 送信动作无效、角色尚未携信就要求交付，或角色没有可用于与目标 NPC 交互的确认位置 |
| `3012` | 穿戴请求缺少目标状态，或角色尚未获得指定饰品 |
| `3013` | 组队动作或字段无效、目标当前无法组队、关系号已过期，或当前角色无权执行该动作 |
| `3014` | 无可用的补给兑换点、位置未确认或距教官过远、可用徽记不足，或兑换目标无效 |
| `429` | 本会话排队请求过多或 Realm 数据访问满载，带 `retry_after_seconds`，请求未执行 |

同一账号在一个 Realm 内至多一个 Realm Session。新会话兑换成功后，Realm 向旧会话推送
`RealmSessionDisplaced`（1409，`request_id` 为 0）并关闭它；旧会话尚未回包的请求不再回包，
已提交的写入保持有效。新会话从选角阶段开始。

一次典型的 Realm Session 时序（心跳每 10 秒穿插其间，图中省略）：

```text
客户端                                   Realm
  │ EnterRealm(1304, 票据)              │
  │────────────────────────────────────▶│ 验票、单次兑换（不读玩家数据）
  │◀──────── EnterRealmAccepted(1305) ──│ 进入选角；同账号旧会话收 1409 后被关闭
  │ ListCharacters(1401)                │
  │────────────────────────────────────▶│ 有界工作者读角色
  │◀───────────── CharacterList(1402) ──│
  │ CreateCharacter(1403, name)         │ （可选，至多 3 个）
  │────────────────────────────────────▶│
  │◀────────── CharacterCreated(1404) ──│
  │ SelectCharacter(1405, id)           │
  │────────────────────────────────────▶│ 核对归属并写入上次所选
  │◀───────── CharacterSelected(1406) ──│ 进入游戏中，回 training_seq = n
  │ Train(1407, seq = n + 1)            │
  │────────────────────────────────────▶│ Lua 规则 + 条件写
  │◀──────────────── TrainResult(1408) ──│
```

客户端断线后重走登录链取得新票据，入场后重新选角；`CharacterSelected.training_seq`
告诉客户端下一次训练应使用的序号基准。

Login Verifier 的 HTTPS 错误体为 `{code, message, retry_after_seconds?}`：`1000` 请求非法、
`1001` 凭据无效、`1002` 封禁、`1003` 白名单外、`1004` 账号源暂不可用（`503`）、`1005`
验签工作者满额（`503`，带 `Retry-After` 头与 `retry_after_seconds`）。服务端只在生成
`1005` 时增加 `verify_busy_total`。参考客户端收到验证接口的 HTTP `503` 后按
`retry_after_seconds` 退避，缺省 1 秒，最短 1 秒、最长 5 秒。若等待后仍有登录时间则重验。
其他验证失败终止并回到 idle。

Queue Scheduler 对 `POST /v1/queue/tickets` 返回 `202` 前，必须共同确认身份映射和
队列快照。重试同一未过期身份可取回原号与签发时间。等待期间身份已过期时，出队
或返回结果时响应 HTTP `401`、JSON `code=1001`，不附带 `Retry-After`。
身份仍有效但队列满、等待写入超时或持久化
暂不可用时，响应为 HTTP `503`、JSON `code=2002` 和 `Retry-After: 1`。参考客户端
仅在该状态与错误码匹配、重试间隔是有效的正整数秒且登录总窗口仍有余量时，按
提示退避并用原身份再次取号。这一步不会再次请求 Login Verifier，也不重置登录总
截止时间。HTTP 的 `2002` 与 Edge 的未兑换票据错误属于不同协议。

## 初次降级规则

允许从 QUIC 转入 TLS/TCP 的结果只有：

- 客户端构建不支持 QUIC；
- 当前网络明确不可达 UDP/QUIC；
- QUIC 握手超时。

证书链/主机名、ALPN、业务鉴权和协议版本错误属于终止错误。当前规则只覆盖初次
建连；已建立 QUIC 连接断开后需重新走候选选择和鉴权。

## Scene 线契约（S1–S4）

1501–1508 已定义于 `scene/v1/scene.proto`，共用 Envelope v1，编解码在
`game/common/scene_protocol`；S2 已在 Realm 接线进入、移动与查询，选角前回 3003。
S3 已接线 1507 转场，目标必须在服务端允许列表（当前允许分片 1/2，动态模式下承载者可变），不能转向当前分片。请求/响应的 `request_id` 必须非零，1506/1508 推送必须为 0。

`EnterScene{scene_seq}` 不传账号或目标；`MoveInScene{scene_seq,x,y}` 为绝对整数坐标，
范围 0..10000；`TransferScene{scene_seq,target_shard_id}` 只能指定非零目标分片。
场景序号取 1..INT64_MAX，独立于训练序号；`request_id` 不作幂等键。
`SceneCommandResult` 返回操作类型、序号、落点、绑定版本与回放标志。
`TransferScene.include_snapshot`（字段 3）允许客户端请求目标分片的激活快照。Realm 可在首次成功转场的 1502 回执中填入 `SceneCommandResult.snapshot`（字段 6）。快照包含接收角色在目标分片的绑定版本、落点和事件水位。此选项只影响回包，重试仍按同一序号和目标分片识别。旧请求、回放或需要重新同步时使用原回执。客户端收到可用快照后从其水位继续消费事件；附件缺省或不匹配时通过 `GetSceneState` 读取当前状态。
`SceneState` 返回阶段、最后已提交序号/结果、确认落点、当前版本，以及可用时的快照；
首次进入前序号与版本为 0 且无落点。撤销后保留最后结果但版本可比该结果更新。

快照包含稳定 shard_id、分片 incarnation、事件水位和至多 16 个互不重复的角色成员；每个
成员只有角色 id、绑定版本与位置，位置必须属于该分片。事件带递增序号、加入/移动/离场
类型及成员，`SceneUnavailable` 带分片、绑定版本及 1..5 秒重试建议。游戏中 active 状态
必须含快照；接收者仍须核对水位、绑定版本和本地当前路由，结构解码不代替状态机校验。
所有 Scene Envelope（含头）上限 64KiB；坏帧、版本不符、错误消息编号、缺必需值、未知
枚举、越界坐标、错分片或重复成员均拒绝。

场景业务使用 1999 `EdgeError` 的以下错误：

| 错误码 | 含义 |
|---|---|
| 3101 | 尚未进入或正在切换 |
| 3102 | 位置或目标参数不合法 |
| 3103 | 序号非法或同序号不同参数 |
| 3104 | 确定未提交且 Scene 暂不可用 |
| 3105 | 结果不确定，必须查询或以同一业务指令重试 |
| 3106 | 绑定失效，需重新进入 |

### Realm 与 Scene 内部契约

`scene_internal/v1/scene_internal.proto` 独立于客户端线；S2 独立监听使用 TLS/TCP、双向
服务身份校验及 ALPN `realmmesh-scene/1`，不接收客户端票据。双方只信任配置的服务 CA，
按精确 DNS SAN 校验实例角色身份，不接受 CN 回退或通配符。Scene 的客户端允许列表与
Realm 的服务端身份均由服务配置指定；框架不认识游戏服务角色。
内部帧同样使用长度帧与 Envelope v1：1601 `SceneRequest`、1602 `SceneReply`、
1603 `ScenePush`，由 `scene_internal_protocol` 编解码。两组消息不会互相认领。
所有内部消息带 `realm_incarnation`、`scene_instance_id`、`scene_incarnation`（各为
1..128 个非空白可打印 ASCII 字节），用于认证后再核对进程代次；字段不能替代 TLS 身份。
Route 含非零 realm_id、character_id、binding_epoch、session_binding 与 shard_id；动态模式额外要求非零 shard_version，0 只兼容静态模式。

| operation | 请求必需内容 | STATUS_OK 回复必需内容 |
|---|---|---|
| 1 PREPARE | Route、scene_seq、32 字节 command_digest、location | Route、scene_seq、location（暂存，不可见） |
| 2 PROPOSE_MOVE | Route、scene_seq、command_digest、location | Route、scene_seq、合法候选 location |
| 3 CONFIRM | Route、scene_seq、command_digest、已持久 location | Route、scene_seq、location（已应用） |
| 4 ACTIVATE | Route、scene_seq、command_digest，不带 location | Route、scene_seq、原子快照 |
| 5 SNAPSHOT | shard_id，动态模式另带 shard_version；无 Route/序号/摘要 | 快照，无 Route/序号 |
| 6 REMOVE | Route，无序号/摘要/location | Route，无序号 |
| 7 SET_DRAINING | 动态模式 draining=true、drain_id、drain_timeout_ms，无角色字段 | draining、active/prepared_members、drain_phase、drain_id、shards |
| 8 STATUS | 无角色、分片、序号、排空参数 | dynamic、business_ready、draining、drain_phase、drain_id、shards 与成员总数 |

成功值为 1 OK；拒绝值为 2 INVALID、3 STALE_BINDING、4 BUSY、5 DRAINING、
6 NOT_FOUND、7 UNAVAILABLE。拒绝回复只回身份、操作和关联 ID，不夹带半份候选或快照。
请求/回复关联 ID 非零，1603 推送 ID 为 0、携带完整 `SceneEvent`。角色操作的 location、
快照 shard_id 必须与 Route 一致。字节摘要是规范业务参数 SHA-256；数据库使用等价的
64 字符 hex 表示，摘要不含 request_id、序号或传输身份，重放还要核对序号与原结果。

动态 `STATUS{scene_incarnation="discover"}` 只作认证后的业务就绪/进程探测，不授予分片。
`ShardStatus` 含 realm_id、shard_id、承载 version、active_members 与 prepared_members，
至多两个不同分片，单片各至多 16 人；回复聚合成员数必须与分片之和相同。`DrainPhase` 为
IDLE、RUNNING、COMPLETE 或 FAILED；COMPLETE 必须零成员、零准备、零承载且业务停用。
`drain_id` 为 1..128 非空白可打印 ASCII 字节，单次截止为 100..60000 毫秒；相同标识重复调用
不延长截止、不中断存量移动，失败后以新标识继续尝试。管理通道沿用 Realm 服务身份的 mTLS
允许列表，公网票据或其他服务证书不能调用；状态字段不是角色授权凭据。

### 已实现的持久边界

`RealmSceneStore` 由既有 `MongoPlayerDataStore` 实现：`initialize_scene` 惰性建立空状态，
`scene_state` 回读，`commit_scene` 原子推进指令结果，`revoke_scene` 条件撤销绑定。
`character_scenes` 使用复合 `_id{realm_id,character_id}` 保证唯一；读写均先核对不可转移的
角色归属。与训练字段分离，不修改 AccountStore 或登录读路径。
进入/重绑和转场递增 binding_epoch；移动保留版本；撤销只递增版本、清除 owner，保留
确认落点及最后序号。绑定与场景序号不允许 INT64_MAX 回绕；域 id 仍保留完整 uint64。

提交的过滤条件包括当前版本、完整旧 owner 与前一场景序号；owner 包含 Realm incarnation、
会话绑定、Scene 实例与 incarnation，动态模式还包含 shard_version。进入不能改变既有落点，移动不能改承载者或分片，
转场不能换 Realm 会话；合法移动判定由 SceneShard 负责，单步曼哈顿距离上限 100。
相同序号只有业务参数、结果位置、结果版本与结果 owner 全部相同才回放，不重复写。
已发出的写若驱动或结果解析失败，抛 `SceneWriteUncertain`；调用方不得宣称未生效。
`resolve_scene_write` 只在回读到精确结果时确认已提交，缺记录、旧值或被覆盖历史都仍是
Unknown；禁止把一次旧值回读当作允许重新编号的依据。

## 演进规则

开发服务组的停止协调使用本地 `.runtime/supervisor.shutdown` 文件；它属于
[开发 Supervisor 的进程控制](architecture.md#开发服务组的监督与停止143)，
不作为客户端消息、HTTP 接口或服务发现字段发布。

MongoDB 共享开发连接使用仓库外私有配置、TLS、账号认证及 SSH 隧道；这仅改变
Player Data Store 的部署连接，不改变上述客户端消息、HTTP 契约或凭据线格式。

自动化测试的真实副本集由本地辅助进程初始化并确认可写 Primary；一次 CTest 运行
共享后端时，每例仍用独立数据库，生命周期绑定该 CTest 所有者。其命令行、就绪与退出
状态属于[测试编排接口](../tests/README.md#mongodb-夹具初始化119)，不发布为客户端
消息、HTTP 接口或服务发现字段。

- 已发布字段编号和消息 ID 不得复用。
- 删除字段使用 `reserved`。
- 兼容新增字段使用新编号，接收方接受未知字段。
- 破坏兼容性的变化进入新包版本并提升 Envelope 协议版本。

内部通道先以配置的 shard_id 做 `SNAPSHOT{scene_incarnation="discover"}` 探测：仅在 mTLS
身份验证成功后返回该 Scene 的新运行 incarnation；所有角色操作必须携带精确 incarnation。
准备成员与移动候选各保留三秒，同一角色分别只留一个。同一连接按原绑定、序号、摘要与落点
重发 PREPARE 成功后，准备成员的三秒激活窗口重新计时。重复激活或确认同一已提交指令不会增加事件。
已提交但候选过期时，Realm 可用权威落点重新 PREPARE/ACTIVATE 同一绑定；不会重新写入或
重复发布已生效的事件。旧版本 REMOVE 不删除新版本成员。

EnterScene 完成表示 Realm 已取得激活快照；参考客户端随后以 GetSceneState 获取快照，
以其水位衔接 SceneEvent。Realm 对重复事件去重，发现缺口主动重取快照，并发出
SceneUnavailable，暂停该观察者事件直到 GetSceneState 交付快照；不把缺口后事件直接透传。
Scene 链路失败同样发出暂不可用通知，权威已确认落点保持。参考客户端的 poll_scene 与
场景请求复用同一 Realm 帧流，心跳和训练不会吞掉推送；有界缓存满时终结该客户端会话。


S3 的 TransferScene 与进入/移动共用同一序号。服务端冻结该角色变更，结算已派发移动；
B PREPARE 不可见成员后，Realm 以旧版本、完整 owner 与前一序号 CAS 原子切到 B，随后
B ACTIVATE 并交付快照，A REMOVE 独立执行。提交前失败保留 A，提交后激活失败为 3105，
只能从已提交的 B 落点恢复；移除失败不能回滚或阻塞 B。条件移除不会删除后续新版本。

GetSceneState 不推进序号，返回最后持久结果；重登或同名 Scene 重启后可能为 UNAVAILABLE。
同序号重试只回放已存结果，不复活旧 incarnation/旧会话的成员；需要重新进入时以最后序号
加一 EnterScene 取得新 binding_epoch，落点保持。恢复前后的旧条件写必须失败。
跨分片切换后丢弃源实例事件；旧 LEAVE 只可移除观察者快照中同版本的旧成员，不能移除新成员。


S4 动态承载使用 `SceneShardStore`：`scene_shards` 按 `(realm_id,shard_id)` 唯一，保存承载者
instance_id/incarnation、version 与 draining；释放保留记录并增加版本，不删除或复用编号。
`scene_instances` 的接纳状态与分配、排空互相栅栏。新承载/释放增加版本，draining 标记不
改变版本；新进入/转场提交要求目标未排空，存量移动仍可提交。角色条件写与分片承载栅栏在
同一 majority/journal 事务内完成，旧承载或旧 incarnation 不能推进角色落点。

动态快照与事件的 `shard_incarnation` 为进程 incarnation 和承载版本的组合，外层
`scene_incarnation` 仍是进程身份。故障重建保持 shard_id 和数据库落点，客户端显式以
下一 EnterScene 取得新角色版本。Scene 同时承载两片时，Realm 额外按 shard_id 过滤推送。

排空产生的服务端 Transfer 与客户端动作共享 scene_seq：先结算已到达指令，再以最后序号
加一提交转场，结果同样可查询和回放。成功后 1508 通知客户端读取 SceneState，取得新序号
及目标快照继续；它不表示已确认落点丢失，查询可能已是 ACTIVE。若在序号竞争中收到 3103，
先查询当前结果，不能自行跳号。未确定的持久写、目标激活和源移除没有结算前，不报告排空完成。


S5 验收不增加消息号或改变 wire 字段。参考客户端最多缓存 256 条未消费的 Scene 通知，
溢出关闭该 Realm Session，避免无界内存；其他会话与分片继续服务。客户端重新登录、选角后
查询权威状态，再以最后序号加一 EnterScene，取得新绑定与完整快照；旧通知和绑定不复用。
MongoDB 在 initialize_scene 读取/初始化阶段不可用时返回 3104；发出场景提交之后结果不确定
才返回 3105，不能仅凭“数据库命令失败”把两个阶段混为一谈。两条边界及恢复后序号/落点
均由阶段故障矩阵核对，报告缺少证据时不宣称验收通过。服务端 TLS 出站满额也会关闭
该会话；写入遇到 WANT_READ/WANT_WRITE 时保持原字节长度重试，后续排队字节单独发送，
避免背压期间改变重试参数导致 bad write retry。


## Chat线契约（C1–C5已实现，C5不改线格式）

`chat/v1/chat.proto` 定义 1701–1706 客户端消息与 1801–1803 内部消息；两组的编号白名单
独立，均沿用 Envelope v1。`game/common/chat_protocol` 提供严格双向编解码，非法对象编码
抛 `std::invalid_argument`，非法输入解码返回空值。所有 Envelope **含头**至多 65536 字节；
请求/响应 request_id 非零，通知为零。未知字段按 protobuf 演进规则保留，未知枚举拒绝。
C2已有独立chat身份、内部TLS监听和频道状态机；C3已接通Realm/客户端业务调用，C4验证双承载
转场隔离，C5补齐组合故障与阶段报告。C5只增加验证，不增加消息号、字段或错误码。

### 值与客户端消息

- `Channel{realm_id,kind,shard_id}`：realm_id非零；kind为1 SCENE或2 REALM。
  SCENE只允许shard_id=1/2，REALM必须为0；客户端只用kind选择当前服务端派生频道。
- `Epoch{channel,chat_incarnation}`：轮次包含完整频道；incarnation为1..128个非空白可打印
  ASCII字节。不同轮次/频道序号不比较，空频道仍不能复用同轮次的序号。
- `Membership{channel,character_id,realm_incarnation,session_binding,generation,scene_binding_epoch}`：
  角色和会话非零，Realm incarnation同上。Scene资格必须有场景绑定版本，Realm资格必须为0。
  generation在每条活动Realm–Chat链路上跨角色/频道严格递增，不能按资格各自重用。
- generation、link_generation、scene_binding_epoch及消息/发送计数取1..INT64_MAX，水位允许0，
  耗尽拒绝且不回绕；角色/会话ID仍支持完整非零uint64。
- `Receipt{epoch,channel_seq,client_send_seq}`：只表示内存在线Accepted，不表示持久、送达或已读。

| 消息 | 严格形状 |
|---|---|
| GetChatState | 仅kind；不接受可信发送者身份 |
| ChatState | kind、phase、资格代次、Epoch、join_watermark W、last_client_send_seq及可选last_receipt |
| SendChat | kind、资格代次、expected_epoch、client_send_seq和原始text；Epoch频道种类须与kind一致 |
| ChatSendResult | kind、资格代次、Epoch、client_send_seq、outcome、reason、可选receipt和retry_after_ms |
| ChatMessage | 接收者资格代次、Epoch、channel_seq、sender_character_id与text；发送者也收自己的推送 |
| ChatUnavailable | kind、非零有限reason及rejoin_required；不表示场景或训练丢失 |

phase为1 UNAVAILABLE或2 ACTIVE。UNAVAILABLE只带kind/reason，不夹带旧资格、轮次、水位或
回执；ACTIVE必须带有效资格/Epoch，reason=NONE。last_client_send_seq=0时无回执，否则必须
匹配回执的发送序号/Epoch，且回执channel_seq减原加入水位W不得小于last_client_send_seq。回执channel_seq也不得小于
client_send_seq；校验用减法防溢出，初次JOIN可以W=0。
重复活动JOIN必须回原Epoch/W和原发送回执；C2的ChatChannels保存这些状态，结构解码仍不代替状态机。

text是1..512个UTF-8字节，拒绝过长/截断/孤立续字节/过长编码/代理码点/超出U+10FFFF、
NUL和ASCII控制字符（含CR/LF/DEL）；保留原始正文，不归一化、不去首尾空格。proto用bytes，
避免protobuf在非法UTF-8错误日志中打印正文。应用日志和指标也不得记录原始正文。

outcome为1 ACCEPTED、2 REJECTED或3 UNKNOWN：

- ACCEPTED必须有同Epoch、同client_send_seq的回执，reason=NONE，retry_after_ms=0。
- REJECTED无回执且reason非零，不能用OUTCOME_LOST/GAP当作确定未受理。
- UNKNOWN无回执，reason仅DEADLINE/OUTCOME_LOST/UNAVAILABLE，重试建议为0；不能自动换号重发。

同资格每次新SEND必须last+1，至多一个在途；只保留最后受理的原始参数与回执。同号同参数
返回原回执且不重发，同号冲突、过旧或跳号拒绝。STATE无记录不证明迟到请求不会受理；资格
结束或重启后不承诺恢复旧回执。C2已实现以上状态迁移、受理前资源预留及有界分发，C1编解码只校验形状。

| reason编号 | 含义 |
|---|---|
| 0 | NONE |
| 1–5 | NOT_CONFIGURED、UNAVAILABLE、NOT_MEMBER、STALE_MEMBERSHIP、WRONG_EPOCH |
| 6–10 | INVALID_TEXT、RATE_LIMITED、BUSY、DEADLINE、OUTCOME_LOST |
| 11–15 | INVALID_SEQUENCE、SEQUENCE_CONFLICT、GAP、RESOURCE_LIMIT、COUNTER_EXHAUSTED |

REJECTED的RATE_LIMITED/BUSY/RESOURCE_LIMIT必须带1..1000ms建议，其他原因不带重试建议。
DEADLINE可以表示派发前确定拒绝或派发后UNKNOWN，接收者必须按outcome判断，不能单看reason。
EdgeError新增3201（Chat输入形状非法）与3202（尚未选角）；C3由RealmSessions在客户端入口发出这些业务错误。

客户端C3入口为`RealmSession::chat()`：GetChatState只取当前状态/最后回执；SendChat由应用显式
提供原资格、Epoch、序号与文本。调用等待期间按类别缓存1705/1706，收到1704不推进1705水位。
派发后超时回Unknown；同资格/轮次原参数重试可返回原回执。旧Unknown之后被旧资格拒绝不改变
原结果的不确定性。客户端初次取状态前的推送有界暂存，取得原W后过滤；重复状态不重置通知水位。

### Realm–Chat内部线

C2内部线使用独立TLS/TCP、`realmmesh-chat/1`、服务CA和精确DNS SAN允许列表；编解码不提供认证。
`Link{realm_id,realm_instance_id,realm_incarnation,chat_instance_id,chat_incarnation,link_generation}`
的身份字符串均为1..128个非空白可打印ASCII字节。HELLO请求只留chat_incarnation为空、
link_generation=0，成功回复取得精确轮次与新链路代次；拒绝HELLO回显请求形状。其余消息必须
携带完整活动链路。C2核对证书/允许实例/Realm并替换旧链路，不允许etcd或客户端票据授权。

| operation | 请求必需内容 | STATUS_OK回复内容 |
|---|---|---|
| 1 HELLO | Link探测形状，无资格/SEND | 完整新Link，无资格/状态/发送结果 |
| 2 JOIN | Link、完整Membership | 同Membership、ACTIVE ChatState（原Epoch/W/最后回执） |
| 3 LEAVE | Link、完整旧Membership | 同旧Membership，无状态/结果 |
| 4 SEND | Link、Membership、SendChat | 同Membership、ChatSendResult；OK不等于Accepted |
| 5 STATE | Link、Membership | 同Membership、ACTIVE ChatState；无资格用失败状态 |

status取1 OK、2 INVALID、3 STALE_LINK、4 STALE_MEMBERSHIP、5 FORBIDDEN、6 BUSY、
7 UNAVAILABLE。非OK只回Link/operation/status，不夹带半份资格、状态或回执。内部通知1803带
Link、接收者Membership与ChatMessage，ID=0。编解码要求资格Realm/Realm incarnation匹配Link、
嵌套资格代次匹配、频道匹配且Epoch Chat incarnation匹配Link；它无法确认一个非零角色ID是否
属于已认证会话，也不能确认配置承载者。C2核对活动连接和配置Realm；C3由RealmChat核对当前会话、已激活场景绑定、角色和精确资格。
旧链路完成、旧LEAVE和旧JOIN不能影响新资格；LEAVE先到也要推进链路highest_seen_generation，
活动资格的重复JOIN回原水位；具体有界状态机见[规格](specs/2026-10-23-chat-reference-loop.md)。

### 资源边界

轻量`chat_limits.hpp`固化规格中的三个频道、至多两个实例、64角色、每角色2资格、Scene16人/
Realm64人、每资格一个在途、5条/秒/突发10条、内部64请求、每链路8排队、1秒总截止、
1024待分发事件/4MiB、每客户端256通知/256KiB、16条传输连接、每轮64请求/64推送/每资格一个新
SEND、每链路1MiB出站及最多64接收者。`ChatBudget`的纯预留检查同时校验计数和字节，以减法
避免size_t溢出；C2实现服务端原子占用/释放、公平调度、计时器及TLS出站拒绝；Realm的全角色跨频道限流与
未收结果预算已由C3在独立Chat IO/帧完成边界实现。
运行、排队、待撤销和未收结果的占用都必须计入。C1单测不证明真实网络。C2的生产进程测试
证明内部mTLS/排序/回执与单帧TLS输出预算拒绝；C5另以生产1MiB上限验证真实慢端积压，且与
参考客户端第257条通知触发的本地缓存溢出分别留证。两者都不改变Accepted仅表示在线内存受理、
Chat重启后新Epoch不恢复旧回执的线语义。

## 好友玩家协议

选角后，玩家在原 Realm Session 发送 1911，Realm 用 1912 回显非零 `request_id`。参考客户端通过 `RealmSession::friends()->friend_command(command, deadline)` 发起调用，按关联号匹配回复。消息定义见 [friends.proto](../proto/realmmesh/friends/v1/friends.proto)。操作、状态和名单字段与[内部 RPC](#好友服务内部-rpc)共用同一套枚举和规则。

| 消息 | 字段和约束 |
|---|---|
| `FriendCommand` 查询 | 只填 `operation`（1）。`LIST_FRIENDS`、`LIST_REQUESTS`、`LIST_BLOCKLIST` 只读取当前角色的名单 |
| `FriendCommand` 订阅 | 只填 `operation = WATCH_UPDATES`（值 10）。由 Realm 在当前会话登记，重复登记返回 `OK`。结束会话即失效 |
| `FriendCommand` 修改 | `operation`（1）为 `APPLY`、`ACCEPT`、`REJECT`、`REMOVE`、`BLOCK` 或 `UNBLOCK`。同时提供 `target`（4，非零 Realm 和角色编号）、`mutation_id`（5，16 字节）和 `issued_at_ms`（6，首次发起时的正 Unix 毫秒值） |
| `FriendCommandResult` | `status`（1）、`entries`（2）、`outcome_unknown`（3）。仅查询成功时带完整名单，最多 256 项。仅修改可能返回未知结果 |
| `FriendNotice` | `pending_count`（1，0 至 256）、`requests_changed`（2）、`friends_changed`（3）。两项变化标志至少一项为真，分别指好友申请队列和好友名单。没有角色详情和修改结果 |

玩家消息保留字段号 2、3、7，禁止提供账号、操作者与内部截止时间。未知字段、内部操作 `SYNC_PRESENCE`、内部消息 1901/1902、反向消息或格式错误的请求均不转交好友服务。尚未选角时合法请求收到 `EdgeError 3003`。入口关闭时回 `UNAVAILABLE`。每个会话最多一个在途查询或修改，重复并发提交或工作池满时回 `BUSY`，没有可用实例时回 `UNAVAILABLE`。服务端总预算 5 秒，含排队时间。好友 Envelope 上限 32768 字节，启用时 Realm 的每个已启用监听至少须能接收这个大小，待发送缓冲至少 32772 字节。

订阅在 Realm 本地完成，不占查询或修改的请求名额。1912 的 `OK` 表示登记成功，好友服务暂时不可用时也能登记。首次成功同步时 1913 包含当前申请数，两项标志均为真。之后按快照变化通知，服务中断后首次成功再发完整提示。接收方按最新数量覆盖旧数量，两项标志分别取逻辑或。通知可穿插在任何请求与应答之间，不确认修改。参考客户端用 `RealmSession::friends()->poll_friend(deadline)` 取出合并后的提示，结束会话时丢弃缓存。

仅 `LIST_FRIENDS` 的 `Entry.presence`（5）允许 `ONLINE`（1）或 `OFFLINE`（2）。旧版条目缺少该字段时读作 `PRESENCE_UNSPECIFIED`（0，未知）。`LIST_REQUESTS` 和 `LIST_BLOCKLIST` 必须省略该字段，非零值使整份应答无效。

修改结果未知时，保留原角色、操作、目标、修改编号和签发时间。重连并选回原角色后可用新的 `request_id` 重发同一修改。后续查询只能说明当前关系，不能确认先前修改的结果。后续尝试遭遇 `BUSY`、`UNAVAILABLE`、身份或参数错误时也不能推断先前修改未提交。哪些状态能确认原修改见下文。重放已确认结果不会重建已删除的关系。

演示网页在 WebSocket 上发送 `{"op":"friend","action":"requests"}`。查询动作还有 `list` 和 `blocklist`。修改动作使用 `apply`、`accept`、`reject`、`remove`、`block`、`unblock`，另附 `realmId`、`targetId`、`mutationId` 和 `issuedAtMs`。角色编号使用十进制字符串，修改编号使用 32 位小写十六进制字符串。独立的 `friend` 回包包含 `action`、`status`、`outcomeUnknown` 和 `entries`，修改还返回 `mutationConfirmed`。名单条目含 `realmId`、`id`、`name`、`sinceMs` 和 `expiresAtMs`。

浏览器通过 `realmmesh-scene-v1` 的选角请求设置 `friendHints: true` 后，兼容进程在选角成功后代发订阅。独立的 `friendNotice` 消息包含十进制字符串 `ownerId`、数值 `pendingCount` 和布尔值 `requestsChanged`、`friendsChanged`，只发往匹配的角色会话。仅 `list` 条目增加 `presence`，使用上面的枚举名。未显式订阅的连接仍能查询名单。

## 好友服务内部 RPC

Realm 与 Friend Service 使用独立的 mTLS TLS/TCP 监听，ALPN 为 `realmmesh-friend/1`。4 字节大端长度后的 Envelope v1 上限为 32768 字节。监听的 `max_pending_output_bytes` 须在 32772 至 1048576 字节之间，低于一整帧或高于上限时拒绝启动。请求为 1901 `FriendRequest`，回复为 1902 `FriendReply`，回显非零的 Envelope `request_id`。错误的消息号、坏帧或零关联号会关闭连接。`realm::game::common::call_friend` 向指定地址尝试一次。`FriendClient::call` 在同一个单调时钟截止时间内完成发现快照读取、连接、收发和切换，最长 5 秒。每次尝试使用一条新连接。[protobuf 定义](../proto/realmmesh/friends/v1/friends.proto)

服务只开放一个名为 `friend_internal` 的监听端点，最多 64 条会话，每连接待发送上限为 1 MiB。`friend.requests_per_round` 控制每轮可提交的请求数，默认 64，允许 1 至 64。上述设置及申请与修改的时间设置位于 [friend.lua](../configs/services/friend.lua)。

查询与修改中的 `actor` 和 `target` 均为 `(realm_id, character_id)`。Realm 内部调用 `RealmSessions::prepare_friend_call` 时只提供连接编号、操作请求与单调时钟截止时间。该入口限定操作 1 至 9，拒绝 `presence_updates`。未入场、未选角、会话已失效，或请求预填了非零 `account_id` 或任何 `actor` 时，返回空任务。其余请求由 Realm 填入会话账号与当前所选角色。工作线程开始执行时若原会话已经关闭或被顶替，任务在本地返回 `IdentityRejected`、`FORBIDDEN` 和零次尝试。

好友服务从经过服务 CA 和精确 SAN 允许列表验证的客户端证书取得服务身份，按 `friend.realm_ids` 复核可代表的 Realm，再核对角色归属。调用者配置使用完整的 Realm DNS 名，拒绝前导点、通配符和内嵌的空字符。名单查询只认操作者，省略目标、修改编号和签发时间。

| operation | 语义 |
|---|---|
| 1 APPLY | 发送申请后返回 REQUEST_PENDING。同向重复保留首次申请时间。已是好友时返回 ALREADY_FRIENDS。存在有效反向申请时按 ACCEPT 处理，无需新的申请名额 |
| 2 ACCEPT | 申请不存在或已过期时返回 REQUEST_NOT_FOUND。任一方好友名额已满时返回 LIST_FULL 并保留有效申请。成功时建立双向关系、清理双方申请并返回 FRIEND_ADDED |
| 3 REJECT | 移除收到的申请，允许对方以新编号再次申请。重放原拒绝不会移除新申请 |
| 4 REMOVE | 双向解除好友关系。删除后在重放窗口内重试原 APPLY 或 ACCEPT 只返回原结果。删除或拒绝时目标存在且对应条目已不存在，仍返回 OK |
| 5 LIST_FRIENDS | 返回完整好友名单，每项含角色编号、Realm、当前名字、双方一致的建立时间 `since_ms` 和在线状态 `presence`，`expires_at_ms` 为 0 |
| 6 LIST_REQUESTS | 返回操作者收到的全部有效申请，每项含申请者的角色编号、Realm、当前名字、申请时间 `since_ms` 和到期时间 `expires_at_ms` |
| 7 BLOCK | 拉黑目标，解除双方好友关系并清理两个方向的申请，返回 OK。重复拉黑保留首次时间。满额时拒绝新增并返回 LIST_FULL，保留原名单和申请 |
| 8 LIST_BLOCKLIST | 只返回操作者自己的完整好友黑名单。每项含角色编号、Realm、当前名字和拉黑时间 `since_ms`，`expires_at_ms` 为 0 |
| 9 UNBLOCK | 仅从操作者的好友黑名单移除目标，不恢复好友或申请。目标存在且未被自己拉黑时仍返回 OK |
| 11 SYNC_PRESENCE | 供 Realm 后台批量登记、续期或撤销在线租约，返回订阅会话的当前摘要，禁止通过玩家协议调用 |

`WATCH_UPDATES`（10）只在玩家侧使用。内部 `SYNC_PRESENCE` 只设置 `operation`、`actor.realm_id`、`deadline_ms` 和 `presence_updates`（8）。每批 1 至 32 项。每项 `PresenceUpdate` 含非零 `account_id`（1）、非零 `character_id`（2）、批内唯一的随机 16 字节 `session_id`（3）、`leaving`（4）和 `watch_updates`（5）。后两个标志不能同时为真。每一项都必须属于该证书获准代理的 Realm 和相应账号。身份错误使整批返回 `FORBIDDEN`，格式错误返回 `INVALID`。

成功时 `FriendReply.presence_states`（3）按输入顺序只返回订阅项，`entries` 为空。每份 `PresenceState` 含原 `session_id`（1）、`pending_count`（2）、各 16 字节的 `requests_stamp`（3）和 `friends_stamp`（4）。Realm 逐项核对会话、数量和摘要长度。摘要仅用于比较相邻快照，不进入玩家消息。普通 RPC 不允许夹带这两类批量字段。

单个角色的名单无法生成快照时，`SYNC_PRESENCE` 可在租约事务提交后返回 `OK`，仅对受影响的订阅项提供原 `session_id` 和 `snapshot_unavailable`（5，布尔真）。这种状态不能带非零数量或非空摘要。Realm 不把它转成零申请通知，等下一次快照可用再发送完整提示。未提供标志时仍按正常快照校验。旧 Realm 会因未知字段拒收这批摘要，滚动升级时宜先升级 Realm。玩家端消息格式保持不变。

拉黑或解除拉黑时，目标为自己返回 INVALID，目标不存在返回 CHARACTER_NOT_FOUND。任意一方拉黑期间，新发起的 APPLY 和 ACCEPT 均返回 BLOCKED。服务在判断反向申请和申请是否存在之前检查双方黑名单，回复不含条目，也不指明屏蔽方。双方都解除后才能重新申请。重放旧的 BLOCK 或被屏蔽的请求只返回原结果。

时间字段为 Unix 毫秒。申请默认 7 天过期。`request_lifetime_seconds` 可设为 1 至 604800，返回的 `expires_at_ms` 由首次申请确定，重复申请与配置变动都不会刷新它。过期项不占容量。查询按 `since_ms` 降序，同毫秒按 `(realm_id, character_id)` 升序。

`max_friends`、`max_requests`、`max_blocklist` 各接受 1 至 256 的整数，省略时分别取 200、100、200。超过范围时拒绝启动。降低容量后，已有条目仍全部返回。新增条目时若对应名单已达或超过新上限，返回 LIST_FULL。删除好友、拒绝申请、解除拉黑仍可执行。

Realm 建角允许至多 16 个 Unicode 码点，每个码点至多 4 字节。查询兼容已导入的 1 至 64 字节有效 UTF-8 名字。角色资料缺失、名字为空、含空字符、UTF-8 无效、超过 64 字节或完整 Envelope 超过 32768 字节时，整次查询返回 UNAVAILABLE，回复不含部分名单。

按最大编号计算，嵌套的 `Character` 含字段标签和长度共 19 字节，最长名字含标签和长度 66 字节。非负 `int64` 毫秒值含标签最多 10 字节。每项再计入 `entries` 的标签和长度 2 字节。拉黑记录至多 97 字节，好友多 2 字节在线状态，申请多 10 字节到期时间。成功状态占 2 字节，Envelope v1 的版本、消息号 1902、最大关联号和载荷标签及长度合计至多 20 字节。256 项好友最多 25366 字节，黑名单最多 24854 字节，申请最多 27414 字节，均不含帧外的 4 字节长度头。即便为两个时间字段都预留负值编码所需的 10 字节变长整数加 1 字节标签，整份回复也只需 27926 字节。

修改使用全局唯一的 16 字节 `mutation_id` 和原始 `issued_at_ms`，重试时仅更新本次 `deadline_ms`。已签发满 24 小时或超前超过容差的修改返回 EXPIRED。`future_tolerance_seconds` 默认为 30，范围为 1 至 30。`idempotency_lifetime_seconds` 控制数据库保留时长，默认和最小值为 86400 秒。延长保留时长不会扩大 24 小时的重放窗口。有效期内复用编号而更改操作者、操作、目标或签发时间返回 ID_CONFLICT。提交状态未知或断连后，可向任一实例重试原请求。重试返回最初的业务结果。已因满额返回 LIST_FULL 的修改在名额释放后仍返回 LIST_FULL。已成功的申请到期后，重放原修改不会重新占用名额。重新申请须使用新的修改编号和签发时间。

| status | 含义 |
|---|---|
| 1 OK、2 REQUEST_PENDING、3 FRIEND_ADDED、4 ALREADY_FRIENDS | 查询或操作完成、申请待处理、已建交、原已是好友 |
| 5 INVALID、6 FORBIDDEN、7 CHARACTER_NOT_FOUND | 参数非法、服务授权或角色归属不匹配、目标角色不存在 |
| 8 REQUEST_NOT_FOUND、9 LIST_FULL | 申请不存在或已过期、好友名单、申请队列或好友黑名单已满 |
| 10 EXPIRED、11 ID_CONFLICT | 修改编号的时间窗或绑定校验失败 |
| 12 UNAVAILABLE、13 BUSY | 暂不可用或结果未知、本轮额度耗尽或有界工作池已满 |
| 14 BLOCKED | 申请或同意受屏蔽。调用端取得该已提交结果后，会清除本次修改先前尝试留下的 `outcome_unknown` |

`FriendCallResult` 是本地调用结果。Realm 向玩家传递 `reply.status`、`reply.entries` 和 `outcome_unknown`，将 `state`、`attempts` 和 `instance_id` 留在内部。`instance_id` 指最后尝试的实例，未尝试时为空。

| `state` | 调用端行为 |
|---|---|
| `Replied` | 已取得业务结果或参数校验失败。包括 FORBIDDEN、EXPIRED、ID_CONFLICT、LIST_FULL 和 BLOCKED，直接交给调用者处理 |
| `IdentityRejected` | Realm 任务执行前会话失效，或调用端身份配置无效、证书校验失败、收到明确的 TLS 拒绝或 ALPN 不匹配，停止尝试 |
| `NoInstance` | 完整快照中没有获准且地址可用的端点，未拨号 |
| `Unavailable` | 无完整快照，或连接失败、回复缺失、服务返回 UNAVAILABLE。已有快照时，可在预算内换实例 |
| `Busy` | 客户端满额直接拒绝。若实例返回 BUSY，可在预算内换实例 |
| `TimedOut` | 单次尝试超时且无法继续，或整次调用截止 |
| `Stopped` | 客户端已停止，取消在途等待并拒绝新调用 |

首次订阅尚无完整快照或正在交付变更时，调用端返回 `Unavailable`，不拨号。刷新查询失败或 etcd 范围响应不完整时可继续使用上次完整快照。只有成功交付的空快照或没有合格端点的快照才会导致 `NoInstance`。同名重启期间，旧地址连接失败时可切换到本次快照内的其他获准实例。后续调用从新快照取得新地址，仍按实例编号验证身份。

一次调用最多接触三个不同实例。仅遇到暂时故障、BUSY 或结果未知才自动切换。`outcome_unknown` 汇总本次调用内的所有尝试。若只发生握手超时，修改尚未发出，该标志为假。若修改可能已经发出且未取得确定结果，则为真。后续实例繁忙、身份被拒或停止等待均不能证明先前的修改失败。

调用服务须跨调用保留尚未确认的原请求。新一次调用在发送前失败，即使它自己的 `outcome_unknown` 为假，先前操作的结果仍然未知。有效期内须以原编号、原签发时间、账号、操作者、操作和目标重试，取得事务记录中的原业务结果才能解除不确定性。可确认的修改状态包括 `OK`、`REQUEST_PENDING`、`FRIEND_ADDED`、`ALREADY_FRIENDS`、`CHARACTER_NOT_FOUND`、`REQUEST_NOT_FOUND`、`LIST_FULL` 和 `BLOCKED`。不得自动另发新编号。查询失败时保留原视图，不能把资料读取失败当成空名单。

## 角色数据工作进程 IPC（#186）

[私有协议](../proto/realmmesh/player_data_internal/v1/player_data_internal.proto) 使用 Realm
与其 spawn/exec 子进程继承的 socketpair，不注册网络消息号。双方使用同一二进制。
每帧为 4 字节网络序长度加 protobuf，长度范围为 1..65536 字节。`DataRequest` 和
`DataReply` 的 `version` 均为 2。每个进程只处理一次请求。

请求携带玩家数据配置、账号、Realm、同机单调时钟的绝对工作截止纳秒值和一个操作。
列表与建角使用账号范围，选角及后续操作还要有角色编号。建角携带原名字和角色上限，
训练携带原序号和 Lua 规则计算的目标经验，送信、换装与补给兑换携带对应动作或目标。
回复只含成功标志、角色数据、上次所选角色编号、建角结果或训练是否本次提交，不透传 URI 或驱动异常。
`CreateOutcome` 的 1、2、3 分别代表创建成功、名字占用和角色数达到上限。零值与未知值均表示无有效结果。
创建成功必须恰好返回一个角色，编号非零且名字与请求一致。创建失败不携带角色记录。
过长、截断、版本不符、操作缺失、配置或身份不完整、过期及工作期限超过 60 秒的请求均在访问数据库前拒绝。
Realm 在 `waitpid` 回收进程后才结算请求。

已进入游戏的会话再次建角时立即返回 `3003`，即使上一笔训练写入仍在等待。
若先前的选角尚未完成，后续请求等待其结果并按当前阶段校验。
`realm.data_request_timeout_ms` 包含排队等待，`realm.data_cleanup_reserve_ms` 在该预算内预留回收时间。
客户端线格式不变。`3010` 后会话保持原阶段，不能据此断言数据库已回滚或远端事务锁已释放。
建角按原名字查询，选角可重新选择原角色，训练按原序号重试，送信、换装和兑换沿用原动作或目标。
过期排队请求可能先于同会话更早的在途请求回 `3010`。客户端按 `request_id` 关联，正常业务执行顺序保持不变。

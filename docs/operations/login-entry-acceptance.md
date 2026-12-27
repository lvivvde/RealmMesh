# 实际入场链路压测

这项测试回答两个问题。多少独立账号从验证凭据走到了 Realm？在发号、放行、网关移交和会话保持之间，哪里开始出现积压或重试？

## 环境和边界

在压测机启动独立的 Login Verifier、Queue Scheduler、Gateway 和 Realm 进程，使用四个服务原有配置中的登录限制。每轮创建临时单节点 MongoDB 副本集 `rs0`，导入一批唯一、允许入场的账号，凭据哈希成本为 `interactive`。启动后通过 `mongosh` 核实可写 primary、账号总数、不同账号名数量及允许入场且有凭据哈希的记录数。夹具删除配置中的数据库 URI 环境覆盖，服务只连接本轮回环端口。不得用共享开发库承受测试流量。

各进程启用服务发现。开始测量前，夹具要求四个服务就绪，并从 etcd 读到指定 Gateway 与 Realm 发布的正额度。Queue 只使用实际额度。默认 Gateway 的拉取容量为 1000，单来源凭据速率为每秒 20 次、突发 40 次。Realm 连接上限为 10000。Queue 配置每两秒最多放行 3000 人，受单个 Gateway 限制，每批最多 1000 人。单来源限制还可能在 Attach 阶段触发重试。

压测程序运行 `realm_mesh_loadgen --phase full --polling client`，经 HTTPS 取得身份及号牌，按客户端分档策略轮询，完成 Gateway Attach、Handoff、Realm 直连、票据兑换及心跳。在 Realm 建立会话时计入入场，不要求选角或进入玩法。客户端使用 TLS/TCP 回环测试传输，未验证对端证书。不要将其直接移到跨机器网络。跨虚拟机模式仅把 etcd 移到独立 Linux 节点，客户端 API 和 Raft 各自启用双向 TLS。

## 运行

先按[测试说明](../../tests/README.md)安装构建与测试依赖，包括本地 `mongod`、`mongosh`、etcd 3.6.14 和 Python 3。使用双向 TLS 时还需 OpenSSL 3 命令行工具。测试输入、临时密钥和原始日志放在只允许当前用户访问的目录。

```sh
python3 -B scripts/run-login-entry-acceptance.py --preset dev --tls --profile smoke
```

冒烟使用 12 个账号、两个分片、每片三个并发登录槽。压力组默认 250 个账号、八个分片、每片八个登录槽，每个分片的登录时限 25 秒，保持 8 秒，每 2 秒安排一次心跳。两种模式只给 Queue 传 `--tick-rate 25`，其余服务仍用原帧率。按 `--ticks 20` 可测 Queue 默认帧率。

```sh
python3 -B scripts/run-login-entry-acceptance.py --profile pressure --members 1 --tls \
  --output-dir .local/acceptance/entry-local

for ramp in 0 10 11 12 14 18; do
  python3 -B scripts/run-login-entry-acceptance.py --profile pressure \
    --voters "$VOTERS_JSON" --ssh-config "$SSH_CONFIG" --ramp-seconds "$ramp" \
    --output-dir ".local/acceptance/entry-distributed-$ramp"
done
```

第二组命令依赖[跨虚拟机准备](queue-replica-acceptance.md#跨虚拟机运行)。指定清单后默认选三个投票成员，可用 `--members 1` 只取首节点。回环默认使用单成员，可指定 `--members 3`。测试只启用一个 Queue。不要与独立发号专项或其他重负载共用同一时间窗口。

压力组默认 `--rounds 3`，每轮重新创建数据库、账号、集群和服务。构建和数据导入在计时前完成。已核对构建产物时可用 `--build-dir build/dev-ninja --skip-build`。输出目录必须是新的或空的，默认写入 `.local/acceptance/`。每个分片从账号区间中取唯一连续编号，避免同一账号新连接顶替旧会话。密码只写进受限临时配置并通过环境传给客户端。分片报告、指标和汇总不含密码、私钥或号牌。

### 放大负载

用 `--robots`、`--shards`、`--concurrency` 调整总人数、进程数和每进程并发。总登录槽数是后两者的乘积，实际并发还受每片人数、分批启动和排队时间影响。`--ramp-seconds` 是每片的线性起跑窗口，填零表示立即占满登录槽。`--duration` 应留足最后一批账号的排队和登录时间。保持窗口从本片所有登录任务结束算起，已入场的会话在此之前就开始发送心跳。各片起止时间不同，分片峰值不能相加。

可用 `--shard-start-interval-ms` 错开各片。默认值为零，脚本依次立即启动。设为正数时，至少需要两个分片。片号从零开始，计划启动时间是片号乘以间隔，相对于全局起点计算。每片仍获得完整的登录时限，`by_deadline` 统一按全局起点加 `--duration` 取样。等待启动期间继续采集服务指标。

每片由一个线程串行维护常规心跳。保持窗口结束后，维护线程与复用的登录工作线程共同做[最终探测](../../tools/loadgen/README.md#保持与收尾)。例如每片 32 个账号、3 个登录槽时，维护线程和 2 个辅助线程最多同时探测 3 条连接，32 条连接共用窗口结束后的 3 秒。常规心跳积压时优先增加分片，减小每片人数，同时核对总登录槽数、分片 CPU 和文件描述符余量。增加每片登录槽只提高登录与收尾的并发上限。

最后一片的计划启动偏移、登录时限、保持时间和 20 秒收尾余量之和必须短于 Admission Grant 有效期，以便核对完整放行历史与消费记录。大批量账号的创建时间可通过 `--startup-timeout` 单独设置。每台机器须先核实本轮所需资源。

本次 Linux 测量的初始软上限为 1024。仅在启动压测的子 shell 内将上限调至 8192，
留出监听器、指标、发现及数据库连接所需空间。先用 `ulimit -Hn` 核对硬上限。
复现 1024 账号保持时，在已配置的专用测试环境运行以下命令。

```sh
(
  ulimit -Sn 8192 || exit 1
  python3 -B scripts/run-login-entry-acceptance.py --profile pressure \
    --voters "$VOTERS_JSON" --ssh-config "$SSH_CONFIG" \
    --robots 1024 --shards 32 --concurrency 3 --duration 125 --ramp-seconds 85 \
    --realm-hold-ms 12000 --heartbeat-interval-ms 3000 \
    --output-dir .local/acceptance/entry-1024
)
```

要检查较长时间的心跳，把同一命令中的 `--realm-hold-ms 12000` 改为 `--realm-hold-ms 120000`，输出目录改为 `.local/acceptance/entry-1024-long`。其余参数保持相同。每个分片的最后一次探测仍只有共用的三秒收尾时间。延长保持不会扩大这段时间。

下面的 2048 账号组仍按每片 32 条连接划分。每片最多同时运行三个登录工作线程。为避免历史放行记录过期，把登录窗口设为 165 秒，保持 60 秒。导入 2048 个账号和计算凭据哈希在计时开始前完成，单独给服务启动留出 420 秒。

```sh
(
  ulimit -Sn 8192 || exit 1
  python3 -B scripts/run-login-entry-acceptance.py --profile pressure \
    --voters "$VOTERS_JSON" --ssh-config "$SSH_CONFIG" \
    --robots 2048 --shards 64 --concurrency 3 --duration 165 --ramp-seconds 125 \
    --realm-hold-ms 60000 --heartbeat-interval-ms 3000 --startup-timeout 420 \
    --output-dir .local/acceptance/entry-2048
)
```

做错峰对照时，在同一条命令中加入 `--shard-start-interval-ms 63`，把输出目录改成 `.local/acceptance/entry-2048-stagger`。每片 32 个账号的 31 个间隔各为 125 / 31 秒，将一个间隔平分到 64 片，取整为 63 毫秒。末片计划在第 3.969 秒启动，服务配置与每片起跑节奏保持不变。

### 4 GiB VPS 的起跑节奏

在 [2048 人对照](../research/queue-vm-entry-2026-12-26.md#vps-登录验证繁忙与起跑节奏)中，先将登录时限从 165 秒延长到 208 秒，再将每片起跑窗口从 125 秒延长到 188 秒。三组均保留 63 毫秒的分片启动间隔。第三组三轮均全员完成，未出现验证繁忙或验证重试。末位入场约在第 196 秒。每片保持 60 秒，连续采到全员在线 52.75 至 54.59 秒。

复现第三组时，先准备启用 QUIC 的 Linux Release 构建。三个 etcd 投票成员、临时 MongoDB 和四个服务都在同一台测试机的隔离网络内。每轮使用独立输出目录。

```sh
(
  ulimit -Sn 8192 || exit 1
  python3 -B scripts/run-login-entry-acceptance.py --build-dir build/entry-release \
    --skip-build --tls --members 3 --profile pressure --rounds 1 \
    --robots 2048 --shards 64 --concurrency 3 --duration 208 --ramp-seconds 188 \
    --realm-hold-ms 60000 --heartbeat-interval-ms 3000 --shard-start-interval-ms 63 \
    --startup-timeout 660 --output-dir .local/acceptance/entry-2048-paced
)
```

换机器后，先小批量运行并查看 `verify_busy`、客户端验证失败、末位入场和共同在线时长。若繁忙次数较高，固定时限和分片数，延长起跑窗口再比较。若验证无重试但末位入场接近时限，放大人数前须重新核对收尾时间与 Admission Grant 有效期。

[2560 人三轮测量](../research/queue-vm-entry-2026-12-26.md#vps-2560-人连续三轮)改用每片 40 人、232 秒起跑窗口、93 毫秒分片间隔、242 秒时限和 30 秒保持。三轮最晚在第 241.963 秒采到全员入场，第二轮有两次额度发布失败。用这一档复测时应同时检查时限、共同在线和额度事件。按当前配置，末片偏移、登录、保持与收尾合计已达 297.859 秒。

### 4096 个账号错峰入场

保持 64 个分片、每片 3 个登录槽，把每片账号增至 64 个。每片分 218 秒起跑，相邻账号的间隔约 3.46 秒。将这个间隔分给 64 片，每片延后 54 毫秒。末片计划偏移 3.402 秒，加上 242 秒登录时限、30 秒保持和 20 秒取证余量，合计 295.402 秒，接近 300 秒的 Admission Grant 有效期。不能直接沿用这个时限再加长保持。

在压测机准备好[单独的 Release 构建](queue-replica-acceptance.md)后执行以下命令。先确认投票节点已就绪，软上限覆盖 Realm 的连接、数据库、发现和监听开销。

```sh
cmake --build build/entry-release --parallel 3 --target realm_mesh realm_mesh_loadgen realmmesh_mongodb_fixture realmmesh_test_tls_identity
(
  ulimit -Sn 8192 || exit 1
  python3 -B scripts/run-login-entry-acceptance.py --profile pressure --rounds 3 \
    --build-dir build/entry-release --skip-build \
    --voters "$VOTERS_JSON" --ssh-config "$SSH_CONFIG" \
    --robots 4096 --shards 64 --concurrency 3 --duration 242 --ramp-seconds 218 \
    --realm-hold-ms 30000 --heartbeat-interval-ms 3000 --startup-timeout 780 \
    --shard-start-interval-ms 54 --output-dir .local/acceptance/entry-4096
)
```

每片需要在三秒内完成 64 个最终探测。核对心跳失败分类、每个分片的最后一次探测和服务端心跳总数，再根据时间线判断 4096 人共同在线的时长。本组同时改变了人数、起跑速度和保持时间，不能单靠这组与 2048 人组的差值判断优化效果。

## 判定与复核

就绪检查要求 `/metrics` 返回 HTTP 200，且被测实例只有一个就绪值，值为 1。启动等待阶段的采样编号为 0，起始快照为 1，之后每次采样加一。失败时的 `sample`、`http`、`ready` 可区分未收到状态、读包失败、指标缺失、值不合法和服务未就绪。错误中不写入响应正文。进入测量后任一服务就绪检查失败即判本轮 `invalid`，不跳过该次采样。中止后若远端夹具确认回收，会在 `proof.json` 保留该确认。回收成功不能补齐缺失的测量结果。

以启动第一个分片前的单调时钟为零，按约 100 毫秒的间隔依次采集四个服务。阶段速率等于该阶段最终计数除以首次观测到该值的秒数，计入客户端启动、爬坡和排队，不含之后的保持和回收。各阶段的结束时刻不同。采样有延迟，指标用于观察趋势，不提供逐请求时延。报告中的 `worst_shard_p99_ms` 为各分片 P99 的最大值。

| 证据 | 核验内容 |
|---|---|
| `plan.json`、`shard-*.json` | 运行标识、账号区间、并发、七阶段尝试及失败分类、入场与断连、完成和跳过人数 |
| `*.before`、`*.after`、`timeline.jsonl` | 初始计数为零，采样间隔不超过一秒，水位和累计值不回退，批次数与放行增量一致，所有队列与会话排空。Linux 另记录进程 RSS 与打开的文件描述符数量 |
| `proof.json` | 数据库计数、初始实际额度、服务 CPU、每片退出码、同一 revision 的映射数与各成员 hashkv、放行历史、Admission Grant 消费状态统计及原始输入摘要 |
| `result.json` | 速率、全局登录时限内最后一次观测到的各阶段人数 `by_deadline`、实际在线峰值、队列峰值、限流与关闭、各服务帧数与超预算次数、拉取失败和重试、各阶段客户端统计 |
| `summary.json` | 平台、构建类型、磁盘、可执行文件和脚本 SHA256、轮次结果与总体判定 |

复核会重新解析四个服务的原始指标快照，将所有观测字段与时间线的首尾采样逐项比较。Queue 在同一帧一起发布已发号数、放行水位、排队人数和放行批次。每次采样都须满足 `issued - released = queued`。放行水位增加时，批次数也须增加一次。任何中途样本矛盾都会使结果变成 `invalid`，即使最后全部账号都已成功退出。应保留原始时间线，修正问题后用新目录重跑整组。

对照集群启动和最终取证时的成员身份、版本、已应用索引与快照 revision。每次取证都要求成员认同同一个 leader 和任期。任期、各成员已应用索引和 revision 不得回退，只有任期增加时才允许更换 leader。跨虚拟机模式还检查独立内核、磁盘、回收确认以及每个节点的 etcd 和夹具摘要。新的 `plan.json` 把压测机的两份预期摘要记为 `voter_sha256`。旧计划只能在本轮比较各节点的摘要是否一致，归档复核另与组内 `summary.json` 对照。

含 `shard_start_interval_ms` 的计划还记录每次发起分片进程启动的时间 `shard_start_seconds`。复核检查数量、顺序和时间范围，给出末片启动时间 `last_shard_started_s` 和相对计划的最大延迟 `max_shard_start_delay_ms`。该值不含进程初始化或首次请求耗时。时间线中 Gateway 超预算累计值须单调且与首尾快照一致。`gateway_overruns_by_last_entry` 是从起点到首次采到最终入场人数时新出现的超预算帧数。Gateway 在 Realm 之前抓取，边界存在一次采样内的误差。

每次采样的发号和入场人数均不得超过当时已启动分片的账号总数。每片从发起启动到整轮结束的时间，至少要容纳片内末次入场。若该片所有入场者都完成保持，还须容纳末位入场者的保持时长。若有人入场后中断，无法确认末位是否完成保持，只另核对完成者有足够的保持时间。毫秒计时允许 1 毫秒取整误差。

从启用 `check_budget_leases` 的轮次起，服务退出前还会在一次只读事务中检查 Gateway 和 Realm 各自的实例键与额度键均有租约且两者一致。现版使用单笔事务续约。为兼容既有夹具，结束检查最多等待五秒取得一致的快照。`proof.json` 的 `budget_lease_revision` 不得早于最终存储快照。复核还会检查两个服务的启动、停止事件并分别重算 `budget_publish_failures`，因此须保留 `gateway.log` 和 `realm.log`。即使全员都已完成，非零失败次数也需要排查。

先核对 `verify_busy`。这个字段是 Login Verifier 的 `verify_busy_total` 在 `login_verify.before` 与 `login_verify.after` 两次采样间的增量。工作者未接收请求时返回错误码 `1005` 并记录一次。该请求不会进入 `verify_requests_total`，也没有执行账号核验。客户端的 `phases.verify.by_kind.verify_rejected` 包含多种拒绝，不能与服务端计数相加。一次验证尝试若未收到 HTTP 响应，`WireLoginTransport` 最多重发一次。因此同一次客户端尝试可能在服务端计数两次，不能用客户端验证失败次数限制 `verify_busy`。旧报告的两份快照均无该指标时不生成 `verify_busy` 字段，缺一份、重复或计数回退时复核失败。

连续可重试的 Attach 失败在没有服务端建议时，客户端默认按 200、400、800、1600 毫秒退避，之后维持 1600 毫秒。建议同时看 `phases.attach.failures`、`throttled`、`source_closures` 和末次观测到入场的时间。客户端记录一次失败时，网关也可能已记录限流或关闭，不能将这些计数相加作为失败人数。

一个账号重新登录后可以用新的身份 Token 再次取号。当前容量验收要求验证和发号总数都不超过账号数。若同一账号在 Admission Grant 到期后重新登录，重复验证成功可能使总数超过账号数。脚本将超出总数的轮次判为 `invalid`。保留该轮并从分片核对验证、取号与 Handoff 的成功次数，再与服务端及各副本的映射总数比较。[实测中的一次重新取号](../research/queue-vm-entry-2026-12-26.md#同一账号重新取号)给出了复核例子。

同时在线峰值只说明至少一个采样时刻的在线人数。`all_online_observed_s` 是连续采到全员在线的一段中，首尾样本时间差的最大值。未达到全员在线或仅有孤立采样时为零。结合 `maximum_sample_gap_ms` 查看最大采样间隔。采样无法证明相邻观测间没有瞬时变化。

压测客户端在调用返回时也检查截止时间，超时后才收到的有效心跳仍记为失败。若慢连接占满本片所有收尾槽直到截止，未能发出的最终探测仍计入客户端心跳失败 `realm_timeout` 和 `unexpected_disconnects`。这类失败会影响完成数，但不能据此判定实际掉线。请对照该片的心跳分型、Realm 已认证心跳数和在线人数时间线，另查压测机的 CPU 占用。

客户端每个分片的异常断线数不能超过失败账号数，已经跳过的账号不会进入 Realm。分片内全部账号都跳过时，各阶段尝试数必须为零。若分片中没有账号进入 Realm，心跳尝试数也必须为零。服务端记录的入场数不能超过客户端的 Realm 尝试数。即使有账号未完成，服务端心跳计数也须落在客户端成功次数与尝试次数之间，给响应丢失留下余量。`proof.json` 还须提供 Login Verifier、Queue、Gateway、Realm 和隔离 MongoDB 的 CPU 秒数，每一项都必须是有限非负数。

`complete` 要求全部账号完成、已消费凭证与移交数一致、心跳和会话计数相符、最终无未完成会话且存储证明有效。出现过失败尝试仍须查看分阶段统计。`incomplete` 表示证据完整但存在失败或跳过，`invalid` 表示证据缺失、冲突、采样中断或服务失败。结果的退出码依次为 0、1、2。小规模结果不能证明跨物理机或[云端百万登录](m5-preparation.md)容量。

复核不启动服务，不访问网络。保留原始报告到可信位置，摘要能发现输入变化，无法证明来源。原始运行日志可能含临时地址和内部标识，应限制访问。

```sh
python3 -B scripts/run-login-entry-acceptance.py --reconcile .local/acceptance/entry-local/round-1
```

结果见[跨虚拟机 Queue 与实际入场实测](../research/queue-vm-entry-2026-12-26.md)。连续的可重试 Attach 失败会逐次延长本地等待。排查重试时要同时核对服务端等待建议、Admission Grant 剩余时间与登录总时限，具体边界见[本地等待与凭据到期对照](../research/queue-vm-entry-2026-12-26.md#本地等待遇到-admission-grant-到期)。

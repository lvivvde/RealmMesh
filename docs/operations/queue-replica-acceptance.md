# Queue Scheduler 多副本验收

验收 [ADR-0006 的单活动实例与冷备方案](../adr/0006-stateless-queue-number.md)。
压测机运行一个 Queue Scheduler 和客户端，各组启动一个或三个有投票权的 etcd 进程。
默认使用本地回环。指定 `--voters` 时，压测机与每个投票成员分别使用独立的 Linux 内核。
每轮使用独立端口、数据目录、测试密钥和集群标识。
虚拟机可验证网络复制、重启和失去多数票时的行为，物理宿主机、存储和可用区是否独立须另行记录。

## 运行

需要仓库的 C++ 测试构建依赖、Python 3 和 Bash。若没有固定版本的 etcd，先运行
`./scripts/install-etcd.sh`。也可传入 `--etcd /path/to/etcd` 或设置
`REALMMESH_ETCD_BINARY`。选择本地二进制文件即可，不需要预先启动服务，不连接已有
etcd、MongoDB 或共享开发环境。

**独立冒烟**运行真实三成员集群、Queue Scheduler 和发号结束后的故障阶段。25 Hz、16 个客户端，
每人 40 个身份，每号独立建立 TLS 连接。只验正确性。

```sh
python3 scripts/run-queue-replica-acceptance.py --preset dev --profile smoke
```

**容量对照**建议在可独占的 Linux 机器运行。默认三轮，每轮四组，每组
160 × 768 = 122880 个不同身份。每轮先测 20 Hz 再测 25 Hz，相邻轮交换单节点
和三成员的出场顺序。主验收组为 25 Hz 三成员，每个新号一条新 TLS 连接。
20 Hz 是宿主默认帧率，测试用命令行参数覆盖帧率，不修改部署配置。

```sh
python3 scripts/run-queue-replica-acceptance.py --preset dev --profile capacity \
  --members 1,3 --ticks 20,25 --rounds 3 --connections 160 --depth 768 \
  --pipeline 1 --target 1700 --output-dir .local/acceptance/queue-replicas
```

**发号期间暂停跟随节点**单独运行三轮三成员对照。其余客户端和 Queue 继续工作，
保留进程 CPU 计数。该组会额外读取线性一致快照，结果归入 `control_only`。

```sh
python3 scripts/run-queue-replica-acceptance.py --preset dev --profile follower \
  --output-dir .local/acceptance/queue-follower
```

默认 25 Hz、160 个客户端，每人 768 个身份。持久化进度达到四分之一后，
脚本确认目标仍是跟随节点，发送 `SIGSTOP` 并等待操作系统报告暂停。核查另两票的
成员身份与选主状态。进度达到五分之三后发送 `SIGCONT`。暂停期间至少要有整轮
四分之一的新号落盘。恢复后，原成员必须在仍有新号待发时追到恢复前记录的 revision。
等待过久、发号过早结束、放行水位倒退或节点未追平都使本轮无效。后续执行相同的
冷备、选主、失去多数和端点退出测试。

默认按 preset 配置构建目录，只构建 `queue_replica_probe` 及依赖的 `realm_mesh`、
测试证书。该目标使用 `EXCLUDE_FROM_ALL`，不会加入默认构建和 CTest。用
`--build-dir <已配置的目录>` 可代替 `--preset`。`--jobs N` 控制编译并发数。
确定二进制与源码一致后可用 `--skip-build` 复测。

做性能对照时另建 Release 目录，保留每个输出目录的构建类型和程序摘要。只改构建类型时，
应让两套构建使用同一份源码、编译器和依赖。比较实现前后时，固定构建类型和负载，
分开报告每轮平均值、最慢完整十秒区间与进程 CPU 时间。不要用补测替代未达标轮次。

```sh
cmake -S . -B build/entry-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/entry-release --parallel 3 --target queue_replica_probe
```

把对应命令中的 `--preset dev` 替换为 `--build-dir build/entry-release --skip-build`，
另选全新输出目录。三成员单独重跑缺少完整对照，即使每轮都达到目标，也须保留完整矩阵的结论。

- `--output-dir` 应为全新或空目录。省略时写到 `.local/acceptance/queue-replicas-<时间>-<进程号>`。
  每轮临时目录默认建在该目录内。`--data-root <落盘目录>` 可单独选择数据盘。
  脚本记录文件系统和可用空间，拒绝识别到的 tmpfs、ramfs 等内存盘，显式启用 etcd
  持久刷盘。仍应在宿主确认实际磁盘、虚拟机挂载、缓存策略与生产要求相符。
- `--depth` 是每个客户端发出的身份数。`--pipeline` 指每条 TLS 连接上串行提交的
  HTTP/1.1 流水请求数，支持 1 至 16，必须整除 `--depth`。流水测试单列为对照。
- `--timeout` 默认 360 秒，分别限制身份生成、发号和验签报告阶段。
  `--startup-timeout` 默认 120 秒，限制每个 Queue 进程启动至健康检查可用的时间。
  正常完成、拒绝样本、超时或收到 SIGTERM 时，脚本回收自己启动的进程并删除临时目录。
- 不启动网络服务即可运行判定规则和异常清理测试。命令为
  `python3 -B tests/scripts/queue_replica_acceptance_test.py`。

## 跨虚拟机运行

准备一台 Linux 压测机和三台专用 Linux 虚拟机。压测机需有 OpenSSH 客户端、OpenSSL 3
命令行工具及前述依赖。每个投票节点需有 Python 3、`df`、`/proc`、可写的本地磁盘和
专用测试账户。只使用获准测试的私网，确认压测机可访问各节点的客户端端口，各节点间可互通
Raft 端口。两种端口由节点临时分配。不要把服务端口暴露到公网。

1. 通过受信的 SSH 配置为三个测试账户设置别名，预先核对主机公钥。脚本使用非交互 SSH，
   强制核对主机公钥，关闭转发。密钥、地址清单和 SSH 配置保存在仓库之外。
2. 每个账户在 `~/.tools/etcd-v3.6.14/` 下准备可执行的 `etcd` 和本次代码中的
   `tests/scripts/queue_etcd_node.py`。与压测机逐字节一致，运行前自动核对两个 SHA256。
   脚本不会替换节点已有程序，不依赖常驻 etcd。
3. 编写三成员 JSON 清单。下例使用示意值，每个 `address` 必须是压测机可直达的私有 IPv4。
   如节点间另有专用网络，再为三者分别提供 `peer_address`，否则沿用客户端地址。

```json
[
  {"host":"queue-a","address":"10.0.1.11","peer_address":"10.0.2.11"},
  {"host":"queue-b","address":"10.0.1.12","peer_address":"10.0.2.12"},
  {"host":"queue-c","address":"10.0.1.13","peer_address":"10.0.2.13"}
]
```

在压测机先跑冒烟，随后串行执行两组独立测量。下例中的变量指向仓库外的文件。

```sh
for profile in smoke capacity follower; do
  python3 -B scripts/run-queue-replica-acceptance.py --preset dev \
    --voters "$VOTERS_JSON" --ssh-config "$SSH_CONFIG" --profile "$profile" || exit 1
done
```

若需在相同的请求总数下比较发号期间有无节点暂停，可以固定帧率、连接数和每个客户端使用的身份数。下例两组每轮都发出 153600 个新号。第一组没有运行单成员与 20 Hz 对照，不能单独据此通过正式容量验收。

```sh
for profile in capacity follower; do
  python3 -B scripts/run-queue-replica-acceptance.py --preset dev \
    --voters "$VOTERS_JSON" --ssh-config "$SSH_CONFIG" --profile "$profile" \
    --members 3 --ticks 25 --connections 160 --depth 960 --rounds 3
done
```

单成员对照使用清单首节点。每个节点返回本轮随机值与 Linux 启动标识的组合摘要。
若节点或压测机复用同一内核、程序摘要不同、数据盘为内存盘或成员证据不全，样本无效。
SSH 只承载夹具控制、节点身份材料与日志。Queue 直接访问实际 etcd 客户端地址。
Raft 复制走成员间网络。两条链路各用一个临时 CA，强制双向 TLS，服务端证书包含对应 IP。
CA 私钥留在压测机，节点只取得自身私钥。默认回环模式加 `--tls` 可单独复现双向认证。

退出时各 SSH 工作进程停止自己的 etcd 并清理临时目录。控制通道关闭或空闲 900 秒也触发回收。
远端正常退出须逐一确认清理。若节点断网或主机崩溃，先在相应测试账户核实残留进程和
临时目录，再重新测量。原始日志可能含私网地址和路径，公开时仅保留脱敏结果。

## 计时和故障步骤

1. 在每个 etcd 端点查询成员列表和状态，核对投票成员、ID、URL、集群 ID、任期、
   当前 leader 及已应用索引。为 Gateway 和 Realm 预置 10000 的可用预算。
   保留 Queue 默认每两秒最多放行 3000 个号的策略，分别测量发号和放行。
2. 把活动 Queue 指向 leader，启动健康检查。C++ 夹具使用仓库的 Identity Token
   编码器预先生成独立身份。同一组使用同一个测试账号，每次取新号都用不同的
   `identity_jti`，有效期统一为 30 分钟。该组触发一批同时到期的映射，未覆盖多个
   Lease 到期桶交错回收或不同账号的真实登录。计时包含客户端线程创建、建连、TLS 握手、提交和解析
   `202`。另一个客户端持续查询进度，要求请求成功、放行水位不倒退。
   吞吐按全部确认数除以发号经过时间。客户端完成后停止进度读取，采集服务 CPU，
   用 SIGKILL 结束活动 Queue。随后逐个验签，核对身份、号值、每个客户端的顺序和全局
   号码恰好覆盖 1 至请求总数。验签和冷启动不计入吞吐。
3. 读取权威快照并记录其 revision。等待各成员应用该版本，逐一在相同 revision
   读取本地映射条数并调用 `/v3/maintenance/hashkv`，核对返回版本和哈希一致性。
   冷备从另一个投票成员装载，验证放行水位，在完整号码区间均匀抽取最多 13 个身份
   重放，逐字节比较原号牌。确认第一个号码可获准入并检查下一新号。单节点组在此结束。
4. 三成员组强杀原 leader，核对余下两个成员重新选主、原身份恢复和新号提交，再次
   比对副本。保持 Queue 使用的 etcd 端点在线，强杀另一个成员，等待剩余成员失去
   leader 且无法完成线性一致读。对同一新身份发起两次取号，要求每次均返回
   `503/2002`、`Retry-After: 1`，无号值或号牌。检查 `issue_blocked=1`、健康检查和
   放行水位不变。
5. 用原数据目录和原成员身份重新启动两个进程。确认多数恢复后，原 Queue 仍拒绝写入。
   强杀它并检查三副本。无法确认的最后一笔允许在多数恢复后已提交，也允许未提交。
   冷启动后重试必须得到紧接上一次已确认号码的同一号牌，再重放仍一致。再次核对原号牌、
   新号连续性和三副本状态。
6. 保持多数派可用，单独强杀 Queue 配置的 etcd 端点。检查另两个成员选主成功，
   原 Queue 拒发新号并封锁不确定写入，放行水位不变。停止原 Queue 后，将冷备的
   `etcd_endpoint` 改为存活成员，再验证原号重放、新号连续和重复请求。重启被停成员，
   检查三份最终数据。这一步由验收脚本切换端点，当前 Queue 进程不会自动选择其他成员。

## 结果判读

脚本输出 `summary.json` 路径。每个 `round-<轮次>-<成员数>v-<频率>hz/` 内保存
`result.json`、`probe.log`、Queue 各阶段及每个 etcd 进程的日志。重放用的身份和
号牌只在本地管道与内存传递，不写入报告。汇总记录二进制与脚本 SHA256、平台、构建类型
和存储信息。保留整份输出用于复核。

| 结果字段 | 含义 |
|---|---|
| `measurement.verified`、`confirmed_per_second` | 已验签的连续号数和该组确认吞吐 |
| `measurement.confirmed_by_10s` | 每十秒完成的号数，最后一项是尾段，时长见 `seconds` |
| `measurement.minimum_full_10s_rate` | 所有完整十秒窗口中最低的平均确认速率，短于十秒时留空 |
| `measurement.connection`、`progress` | 独立连接与并发进度请求的样本数和 p50、p95、p99、最大延迟，单位毫秒 |
| `measurement.cpu_seconds` | Queue 和每个投票成员的 CPU 秒数，Linux 从进程统计读取，macOS 使用 `ps` |
| `queue_cpu_ms_per_thousand`、`voters_cpu_ms_per_thousand` | Queue 及全部投票成员每千号消耗的 CPU 毫秒，采样边界包括收尾的进度请求 |
| `after_kill`、`majority.certificate`、`restored.certificate`、`final` | 各阶段水位、映射数、应用索引、指定 revision 和每个成员的 hashkv |
| `cold`、`minority`、`restored` | 冷启就绪时间、重放数、拒绝次数、写入封锁和恢复后的下一号 |
| `endpoint_loss` | 多数派仍可用但配置端点退出时的写入封锁、改连冷启、重放、下一号和成员重新加入 |
| `follower_pause` | 暂停前的成员身份、停顿区间的水位、可用多数票、恢复到指定版本的时间和恢复后水位 |
| `groups` | 每组有效轮数、吞吐中位数、最小值、主验收组标记和判定 |
| 每轮 `topology` | 回环或远端、双向 TLS、控制机与成员启动摘要、文件系统、二进制与工作脚本摘要、回收确认 |

完整容量验收只有在单节点和三成员、20 Hz 和 25 Hz 的各轮都有效，至少三轮且每人
至少 768 个身份，主组**每轮**均达到 1700 号/秒时才返回 `passed`。可提高
`--target`。单节点或 20 Hz 的 `below_target` 保留在分组内，不会跳过其他组。
主组未达标返回 `below_target`，缺失或错误样本返回 `invalid`，两者退出码均为 1。
`smoke_passed`、`sample_passed`、`control_only` 仅表示冒烟、缩短的主组样本或对照
已执行，不能当作完整容量结论。

在故障切换后，成员列表中的首个节点可能是跟随者。夹具每次取证前核对多数派、任期、节点身份与当前 leader，向 leader 线性一致地读取快照。再等待参与取证的各节点应用至该进度，逐个核对同一 revision 的映射数量与 hashkv。读取超时会记录投票成员名和请求路径。若出现超时，保留该轮的全部证据，核对最后完成的故障阶段和成员日志。即使测速已完成，缺少后续一致性证明时，整个矩阵仍判为 `invalid`。

## 离线复核

每轮实测在给出结论前也会复核 CPU 计数和延迟分位数。例如，缺少 p99、p99 高于最大值、成员 CPU 时间为负、每千号开销与原始计数不符都会使该轮判为 `invalid`。

将整个输出目录保留在受信位置。复核只读已有文件，不启动服务、构建、连接 SSH 或访问网络。传入含 `summary.json` 的组目录。

```sh
python3 -B scripts/run-queue-replica-acceptance.py --reconcile .local/acceptance/queue-replicas
```

该命令核对计划和轮次目录，逐一对照 `result.json` 与汇总。以已验签个数、计时和十秒窗口重算确认速率，复核 CPU 计数、延迟分位数、投票成员、同版本哈希、冷启重放、少数派拒发及端点退出。跟随节点组还会检查暂停和追平时的写入进度。远端组必须有独立内核证明、节点工具摘要、双向 TLS 与清理确认。较早缺少压测机启动摘要的预演不能作为跨虚拟机证据。

新报告记录 `recovery_version=2`。三成员冷启重放并取得第一个新号后，重新确认多数票认可的 leader，将结果写入 `majority.before_stop` 再停进程。若当前 Queue 连接的节点已成为 leader，本轮终止并记作 `invalid`，避免把端点故障混入选主实验。停机前最高 revision 须在强杀后快照与新多数派发号后的快照之间，允许跟随节点短时落后。

每轮实测结束和离线复核都检查各阶段的任期、leader 和快照。任期及快照 revision 不能回退，同一任期不能出现两个 leader，同一 revision 的 hashkv、发号和放行水位必须一致。暂停期间每份水位的放行数都不能超过发号数，追平后的放行水位不能高于随后强杀取证的值。较早的两份已知验收脚本未记录停机前的多数票，离线入口按原脚本摘要识别它们，使用强杀后的已知 leader 核对故障目标。这类旧记录无法排除中途换主。

成功输出重算的 `groups`、`verified` 和总体判定。低于目标时保留 `below_target`，缺失或冲突时给出 `invalid`，两种情况均返回 1。复核能发现数据之间的矛盾，无法认证来源，也不再次签发或验证原始号牌。

若提示 `kv/range timed out`，先在该轮的 `error` 区分 `snapshot`（读取 Queue 快照，默认 5 秒）和 `mapping count`（按固定 revision 统计映射，30 秒）。附带的 `request`、`response headers` 或 `response body` 表示触发超时的步骤。单次套接字操作超时不等同于整个取证过程的总耗时。快照或映射核对超时后本轮仍为 `invalid`。保留失败目录，在新目录复测。

## 失败诊断

若出现 `missing HTTPS response`，先看 `probe.log` 的 errno、TLS 错误和完成数，
再核查监听队列上限、并发连接和临时端口。macOS 上 160 个同时新建的连接曾在首个
确认前遇到断管，该样本应记为 `invalid`。不要把较小并发、流水连接或失败后重试的
结果替代正式主组。

若压测期间首次出现 `503`，保留失败时已确认数量和所用端点状态。跨虚拟机测试曾在新建
etcd 连接超过 500 毫秒后进入回读。没有读到完整映射时，Queue 按预期关闭写入。
复测应使用相同连接数、深度、超时和拒发策略。

另一个故障用例检查写入已提交但响应丢失的情况。完整构建后用
`python3 -B tests/scripts/login_entry_acceptance_test.py build/dev-ninja -k lost_commit_response`
运行单账号检查。回环夹具等真实 etcd 提交后丢弃第一次写事务的响应，检查 Queue 只提交一次写事务，随后读回号值映射与快照，客户端一次请求获得原号并成功入场。

参阅[同机三成员实测](../research/queue-replicas-2026-12-26.md)、
[跨虚拟机复测](../research/queue-vm-entry-2026-12-26.md#12-月-27-日跨虚拟机复测)、
[4 GiB VPS 回环对照](../research/queue-vm-entry-2026-12-26.md#vps-回环容量)及
[实际入场链路压测](login-entry-acceptance.md)。

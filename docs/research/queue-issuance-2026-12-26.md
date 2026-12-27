# Queue Scheduler 持久发号对照（2026-12-26）

Linux 回环、单节点 etcd、默认 20 Hz 下，160 个并发客户端各取 16 个新号。
每号单独建 TLS 连接时，三轮确认速率中位数由 **486 升到 1541 号/秒**，单号
P99 中位数由 **1335 降至 123 毫秒**。每条连接流水发送 16 项时，由 1037 升到
2809 号/秒。两种负载分别测量，每轮强杀并冷启动后都能找回原号、继续发号。
[48 条逐轮记录](assets/queue-issuance-2026-12-26.csv)保留了基线波动与各组延迟。

**约 1700 新号/秒的目标需要注明连接方式与并发量。** 160 并发独立建连三轮都未
达到目标。192 并发短测达到 1846 号/秒，[持续一分钟以上](#持续独立建连与大批量映射恢复)
的三轮中位数为 1918 号/秒。在 160 并发的持续对照中，仅将
[独立 Queue 进程的调度频率](#独立-queue-进程的调度频率)调至 25 Hz，中位数由
1598 升到 1996 号/秒。

默认配置每 2 秒最多放行 3000 人，有足够准入额度时长期上限约为 1500 人/秒。
发号提速没有改变放行策略。后续[三成员 etcd 验收](queue-replicas-2026-12-26.md)
覆盖同机复制与故障恢复。专用机器、跨机网络、稳态映射数量和长时间故障重试还需单独验收。

## 测量方法

- 基线为 `5389c779f26fdae35904be670f218f820d8d9f45`，只复制相同的 HTTPS 测试
  夹具。候选为 [ADR-0006](../adr/0006-stateless-queue-number.md) 与
  [ADR-0007](../adr/0007-self-built-minimal-http1-stack.md) 的 2026-12-26 修订。
  最终配对使用 256 的监听队列请求值与每帧最多 12 轮就绪事件。进程测试用独立的
  原始 HTTPS 客户端，不启用登录重试，任何一次请求失败都会使测试失败。
- Linux 为本机 Lima 虚拟机，Ubuntu 26.04.1 LTS、aarch64、内核 7.0.0-43-generic、
  8 vCPU、约 7.7 GiB、GCC 15.2、CMake 4.2.3。macOS 为 27.3.1 arm64、
  Apple clang 21.0.0、CMake 4.5.2。均使用 Ninja 1.13.2、Debug、关闭 ccache，
  每个平台的两版共用相同依赖源码。构建均启用 QUIC，测量只走 HTTP/1.1 与 TLS。
- 每项由夹具启动一个独立的本地 etcd 3.6.14，使用临时数据目录且保留持久写入。
  两个平台的主测量错开执行，每个平台三轮顺序为基线→候选、候选→基线、基线→候选。
  构建、启动、身份 Token 预生成、结果解析与恢复验证均在计时窗口外。吞吐、P50、
  P99 分别对三轮取中位数，分位数按最近秩计算。宿主和虚拟机的磁盘条件不同，
  只在同一平台、同一种负载内比较。
- 进程项启动 `realm_mesh --service queue`，不预置放行预算。先独立取一号作为
  单请求观察，再从创建并发客户端计时至全部接收完成。Linux 两组均为 2560 号。
  macOS 按开发平台缩减，流水线 128 条连接各发 16 项，独立建连 96 并发各发
  8 项。每组都检查每个 `202`、同一连接上的号码递增、全局连续且无重号。测后
  立即 `SIGKILL`，冷启动后验证样本身份重放得到完全相同的号牌，新身份得到下一号。

## HTTPS 确认速率

下表吞吐单位为号/秒，延迟单位为毫秒。表内小数按日志记录的十进制值四舍五入到
两位。流水线的连接耗时包含 16 个应答，独立建连组
的连接耗时对应单号。单独取第一号的三轮样本列在 CSV 的 `solo_ms` 中。

| 平台和负载 | 版本 | 第一轮 | 第二轮 | 第三轮 | 中位数 | 连接 P50 | 连接 P99 |
|---|---|---:|---:|---:|---:|---:|---:|
| Linux 独立建连 | 基线 | 451.03 | 485.63 | 491.19 | 485.63 | 250.85 | 1335.16 |
| Linux 独立建连 | 候选 | 1506.77 | 1541.14 | 1590.27 | 1541.14 | 100.24 | 122.53 |
| Linux 流水线 | 基线 | 374.58 | 1037.27 | 1057.43 | 1037.27 | 1436.62 | 2449.34 |
| Linux 流水线 | 候选 | 2809.22 | 2823.87 | 2807.50 | 2809.22 | 898.79 | 905.55 |
| macOS 独立建连 | 基线 | 211.15 | 215.12 | 163.54 | 211.15 | 437.84 | 537.17 |
| macOS 独立建连 | 候选 | 1521.94 | 1689.09 | 1087.22 | 1521.94 | 52.91 | 104.18 |
| macOS 流水线 | 基线 | 220.15 | 218.68 | 213.81 | 218.68 | 4750.80 | 9288.33 |
| macOS 流水线 | 候选 | 2261.41 | 2262.33 | 2252.22 | 2261.41 | 901.94 | 904.38 |

Linux 独立建连和流水线的确认速率分别为基线的 3.17 倍和 2.71 倍。第一轮基线的
逐号提交和流水线同时偏慢，保留原样本。较早的 8 轮事件处理实验中，同一基线
的流水线中位数达 1747 号/秒。三轮短测的倍率受运行时调度和 I/O 影响。

## etcd 存储成本

每项写入 1700 个不同、同时到期的身份，包含首次 Lease 申请。候选验证每批号码
连续性、最终读回的快照与实际事务次数。基线每号一笔，候选每批写一份快照和
每个新身份的映射。满批 32 项只需 54 笔事务与 1754 次键写入。批 P99 按
`issue_batch` 耗时计算，32 项时仅 54 个样本，P99 等于最慢一批。

| 平台 | 每批上限 | 事务数 | 第一轮号/秒 | 第二轮号/秒 | 第三轮号/秒 | 中位数号/秒 | 批 P99 毫秒 |
|---|---:|---:|---:|---:|---:|---:|---:|
| Linux | 1 | 1700 | 486.34 | 1561.35 | 1486.82 | 1486.82 | 未采集 |
| Linux | 8 | 213 | 5271.80 | 5262.65 | 5392.15 | 5271.80 | 3.24 |
| Linux | 16 | 107 | 8357.03 | 8585.85 | 9357.26 | 8585.85 | 3.12 |
| Linux | 32 | 54 | 11562.20 | 10846.70 | 13675.50 | 11562.20 | 4.66 |
| macOS | 1 | 1700 | 222.41 | 225.10 | 228.06 | 225.10 | 未采集 |
| macOS | 8 | 213 | 1703.89 | 1709.19 | 1469.02 | 1703.89 | 11.14 |
| macOS | 16 | 107 | 2945.94 | 2975.40 | 2900.58 | 2945.94 | 12.12 |
| macOS | 32 | 54 | 5118.27 | 5116.60 | 4871.74 | 5116.60 | 17.88 |

单个请求随本帧提交，无凑批等待。20 Hz 下每帧若只提交一笔 32 项事务，上限为
640 号/秒。现有实现允许排队和在途合计 256 项，由一个写入工作者依次提交至多八笔
事务。等待开始写入的期限为 2 秒，已经提交的写入仍要确认。重放、低并发和混合事务
会改变每批的新号数。存储层对照只用来评估事务成本。

## 建连与调度对照

- 在 Linux 上保持同一批量实现、相同的 160 条流水线连接，分别测 7 次。监听队列
  请求值为 128 时，4 次出现 27 至 32 次监听溢出，并伴随 SYN 重传。改为 256 后
  7 次都没有观察到溢出、丢弃或 SYN 重传，吞吐中位数由 1381.82 提升到
  2813.38 号/秒。计数取自虚拟机全局 `/proc/net/netstat` 的测前测后差值，期间有
  其他测试进程。Linux 的 `somaxconn` 为 4096。其余 HTTP 服务仍请求 128。
- 在独立建连实验中，将每帧的事件轮次上限分别设为 8 和 12，交替对照三次。
  160 并发的中位数分别为
  1542.69 和 1542.61 号/秒。256 并发时为 2151.84 和 2458.96 号/秒，
  P99 中位数由 243.09 降至 153.82 毫秒。选 12 轮，只有第一轮可以阻塞等待。
  每帧没有更多就绪事件时直接结束。
- 追加实验使用相同的隔离服务夹具，每个工作线程先后取 16 个号，每号重新握手。
  每次调用也包含客户端响应解析。最终版三轮中位数在 192、224、256 并发下分别是
  1845.76、2157.71、2466.99 号/秒，对应 P99 为 151.57、155.77、152.77 毫秒。
  这一组用来观察并发变化，与上表流水线数据分开统计。
- 本机 macOS 的 `kern.ipc.somaxconn` 为 128。额外测试中，128 条取号连接再加
  一条进度连接曾在 TLS 握手阶段断开。独立的回环测试也观察到第 129 条待接收
  连接超时。测试端对单个套接字禁用 `SIGPIPE`，让连接失败按断言报告。流水线仍
  保留 128 条同时建连，混合负载改为 127 条加一条进度连接。没有修改系统参数。

## 取号、重放、轮询与放行同时进行

先取得一个已确认号牌，随后六波并发，每条连接流水发送 16 项，其中两项重放
同一身份。另有一个客户端连续新建 TLS 连接读 `/v1/queue/progress`。预置 Gateway
与 Realm 各 100 的准入额度，每 2 秒放行一次。每轮均核对重放的号码与号牌字节、
全部新号连续、同一连接中新号递增、放行水位单调且实际推进。随后强杀并重启，
验证原号仍可取得放行凭据，下一号正确。

| 平台 | 每波取号连接 | 每轮新号 / 重放 | 三轮新号/秒 | 三轮进度查询次数 | 最慢进度查询 | 冷启动至健康检查中位数 |
|---|---:|---:|---|---|---:|---:|
| Linux | 160 | 13440 / 1920 | 2486 / 2507 / 2463 | 61 / 61 / 61 | 119 毫秒 | 0.434 秒 |
| macOS | 127 | 10668 / 1524 | 1076 / 1050 / 1050 | 106 / 108 / 108 | 116 毫秒 | 0.460 秒 |

进度查询速率由上一条请求结束时间决定。这里的放行额度刻意设置得较小，只验证
写入期间仍能推进。冷启动只扫描本次产生的未过期映射，不能推算百万规模恢复耗时。

## 持续独立建连与大批量映射恢复

在上述 Linux 虚拟机上使用与配对测量相同的 Queue 二进制，保留默认 20 Hz。
每轮由 192 个客户端各取 640 个新号，每号一次 TLS 握手，等待应答并解析后再取
下一个号。另有一个客户端连续建立新连接查询进度。身份均预先签发，有效期 30 分钟。
Gateway 和 Realm 的测试额度固定为 10000，放行仍受每 2 秒 3000 人的上限约束。

| 轮次 | 用时（秒） | 新号/秒 | 单号 P99（毫秒） | 进度查询次数 | 最慢查询（毫秒） | 冷启动至健康（秒） |
|---|---:|---:|---:|---:|---:|---:|
| 1 | 64.06 | 1918.34 | 105.23 | 1280 | 97.02 | 3.74 |
| 2 | 64.20 | 1913.94 | 105.35 | 1285 | 100.47 | 3.57 |
| 3 | 64.06 | 1918.32 | 105.03 | 1279 | 98.19 | 3.40 |

三轮合计确认 368640 个新号，取号与进度查询均无失败。每轮校验 1 到 122880
完整且无重复，进度单调。每轮最后一次查询和强杀重启后第一次查询的放行水位都是
93000。等距抽取含首尾在内的 13 个身份重试，号码与号牌字节均与原件一致。
首号仍可取得放行凭据，新身份得到 122881。

每轮重新启动临时 etcd，冷启动计时从启动备用 Queue 进程到健康检查成功。
未覆盖 30 分钟后映射批量过期或百万条映射恢复。该负载使用独立的测试客户端，
没有模拟真实 Gateway 消耗额度。三轮中发号都快于放行，仍会积累排队人数。

## 独立 Queue 进程的调度频率

保持上节的二进制、额度、独立建连和并行进度查询，固定 160 个取号客户端。
只给独立 Queue 宿主传入 `--tick-rate`，没有改变其他进程或放行间隔。
每个客户端先各取 96 个号，每轮共 15360 个。三组顺序依次为 20、25、40 Hz，
25、40、20 Hz 和 40、20、25 Hz。以下各列取三轮中位数。

| 调度频率 | 新号/秒 | 单号 P50（毫秒） | 单号 P99（毫秒） | 每千号 CPU 毫秒 | 平均占用核数（估算） |
|---|---:|---:|---:|---:|---:|
| 20 Hz | 1590.10 | 100.27 | 142.84 | 368.87 | 0.59 |
| 25 Hz | 1987.00 | 80.09 | 114.29 | 355.76 | 0.71 |
| 40 Hz | 2107.35 | 75.02 | 100.54 | 387.80 | 0.81 |

CPU 时间取 Linux `getrusage(RUSAGE_CHILDREN)` 的用户态与内核态合计。
主 Queue 启动前和强杀回收后各采样一次。此时 etcd 仍在运行，备用 Queue 尚未
启动。用差值除以发号用时估算平均占用核数，包含主 Queue 启动和收尾开销，
不含客户端及 etcd。短测对调度和 I/O 敏感。

20 和 25 Hz 的单号 P50 各接近两个调度周期，40 Hz 时接近三个周期。调度频率
翻倍不会让吞吐等比增长。相同并发下，25 Hz 已越过本机的取号对照目标。

为核对持续负载，将每客户端取号数从 96 改为 768，每轮 122880 个新号。
频率按 20、25、25、20、20、25 Hz 的顺序运行。每轮取号持续 61 至 78 秒。

| 调度频率 | 第一轮号/秒 | 第二轮号/秒 | 第三轮号/秒 | 中位数号/秒 | 单号 P99（毫秒） | 每千号 CPU 毫秒 | 平均占用核数（估算） |
|---|---:|---:|---:|---:|---:|---:|---:|
| 20 Hz | 1598.94 | 1594.92 | 1597.95 | 1597.95 | 109.43 | 349.64 | 0.56 |
| 25 Hz | 1998.64 | 1995.93 | 1993.43 | 1995.93 | 88.94 | 333.44 | 0.67 |

六轮共 737280 个新号，未出现请求失败、重号或空号。每轮强杀重启后放行水位
均未倒退，抽样 13 张号牌保持一致，新身份得到 122881。最慢一次恢复健康用时
3.89 秒。25 Hz 的确认速率中位数提高约 25%，平均占用核数也随之上升。每千号
CPU 时间的样本区间重叠，不能据此断言调高频率节省了计算资源。

若在相似机器上以每号单独建连为主，可先用 `--service queue --tick-rate 25`
复测，留意 CPU、放行速率和排队人数。该参数影响整个宿主，默认仍为 20 Hz。
此次只改变独立 Queue 进程。25 Hz 的三轮发完时均有 90000 个号已放行，
剩下 32880 个号仍在排队。

## 故障验证

- `QueueStoreEtcdIntegrationTest.RecoversLostBatchAndMixesReplaysWithNewNumbers`
  在真实提交后分别丢弃应答、抛出异常，回读原号和签发时间。混合新号、重放和批内
  重复身份时保留放行快照。
- `QueueStoreEtcdIntegrationTest.PartialReadBackBlocksWritesUntilColdRestart`
  验证回读缺失时拒绝后续发号、拒绝旧快照，重启再恢复。
- `QueueServiceTest.UnknownSecondCommitPreservesConfirmedPrefixAndStopsReleases`
  验证首批 32 个确认，后续 8 个写入后异常，后续请求收到可重试错误，放行不会
  覆盖不确定的快照。`issue_blocked` 从 0 变为 1，需要重启并校验权威状态。
- `QueueServiceTest.SlowCommitKeepsProgressLiveAndQueuesOneOrderedBatch` 和
  `QueueServiceTest.ExpiresWaitingRequestsBeforeTheyReachStorage` 验证慢写期间
  查询仍可用、排队次数有界，等待过期不会占号。`issue_in_flight` 包含排队和正在
  写入的请求，`issue_batches_total` 统计成功确认的批次，含全部是重放的批次。
- `QueueStoreTest.LeaseGrantExceptionAllowsRetryBeforeFirstTransaction`
  验证申请 Lease 时的传输异常不会误判为提交状态未知，重试仍可从原号开始。
- `WireLoginTransportIntegrationTest.BusyQueueRetriesWithTheSameIdentity` 与
  `OnlyExplicitQueueBackoffWithinBudgetCanRetry` 验证真实 TLS 上收到 `503/2002`
  并有有效重试间隔时，客户端在原截止时间内退避，复用原身份取号。错误码、状态或
  重试间隔不匹配、剩余窗口不足时终止。
- macOS 额外暂停测试存储的写入，分组建立 256 条连接。第 257 个请求得到
  `503` 与 `Retry-After: 1`。恢复写入后收到 1 到 256 的连续号码，原先被拒的
  请求重试取得 257。该实验连续通过 5 次，原始记录在归档的 `macos/cap/run.log`。

## 复现

在仓库根目录准备好构建依赖和 `.tools/etcd-v3.6.14/etcd`，使用全新构建目录。
下列命令复现一轮，再按上面的三轮顺序执行末尾四条 CTest 命令即可比较。基线和候选
的 CMake 均可使用相同的 `FETCHCONTENT_SOURCE_DIR_*` 指向已有依赖源码。

```sh
export REALMMESH_ETCD_BINARY="$PWD/.tools/etcd-v3.6.14/etcd"
mkdir -p build/queue-reference-src
git archive 5389c779f26fdae35904be670f218f820d8d9f45 | tar -x -C build/queue-reference-src
cp tests/cpp/game/queue/queue_process_restart_test.cpp tests/cpp/game/queue/queue_test_https.hpp build/queue-reference-src/tests/cpp/game/queue/
cmake -S build/queue-reference-src -B build/queue-reference -G Ninja -DCMAKE_BUILD_TYPE=Debug -DREALMMESH_CCACHE=OFF
cmake -S . -B build/queue-dev -G Ninja -DCMAKE_BUILD_TYPE=Debug -DREALMMESH_CCACHE=OFF
cmake --build build/queue-reference --parallel 3 --target queue_process_restart_test queue_store_etcd_integration_test
cmake --build build/queue-dev --parallel 3 --target queue_process_restart_test queue_store_etcd_integration_test
ctest --test-dir build/queue-reference -j1 -V --no-tests=error -R '^QueueStoreEtcdIntegrationTest\.MeasuresIssuanceWriteLoadAgainstTarget$'
ctest --test-dir build/queue-reference -j1 -V --no-tests=error -R '^QueueProcessRestartTest\.Confirms(PipelinedBurst|FreshTlsPerTicket)AtDefaultTickRate$'
ctest --test-dir build/queue-dev -j1 -V --no-tests=error -R '^QueueStoreEtcdIntegrationTest\.(ComparesBoundedIssuanceBatchSizes|MeasuresBatchedIssuanceWriteLoadAgainstTarget)$'
ctest --test-dir build/queue-dev -j1 -V --no-tests=error -R '^QueueProcessRestartTest\.Confirms(PipelinedBurst|FreshTlsPerTicket)AtDefaultTickRate$'
```

CI 的 Linux M2 同时要求逐号、批量、流水线和独立建连四组有效记录。只设正确性、
成功率与证据要求，速率用于同条件对照。M3 另按顺序运行 10000 个取号机器人和
2000 个进度机器人。完整步骤见 [Linux 验收规格](../specs/2026-10-01-linux-login-chain-m1-m4.md)。

[逐轮 CSV](assets/queue-issuance-2026-12-26.csv) 的 SHA256 为
`1cfe0bc3cf3323c3edc561a13e94b5d7fa389932ff3697ea9724c9ecc5efba68`。
`pair` 是配对轮次，`run_start_utc` 为该版本这一轮的起始时间。`storage`、
`pipeline` 和 `fresh` 分别表示存储、流水线和独立建连。基线的 1700 笔事务按
原版逐号提交路径计，候选记录实际调用数。空列表示不适用或未采集。

本机原始证据归档 `.local/acceptance/queue-issuance-20261226-paired.tar.gz` 包含
两版的 CTest 日志、构建与二进制信息、队列补丁、补充实验、失败记录及文件校验表。
主表使用 `paired-12`，混合负载使用 `mixed-12`，其余记录属于调优和故障复现。
归档 SHA256 为 `e2a3ff893eefc3faec583762a0fde074f3f1023b0b5ea99193a377120a36bef0`。

[18 条持续负载与频率对照记录](assets/queue-issuance-2026-12-26-tuning.csv)
的 SHA256 为 `24261ce62ed7500e6dbfa784a5c95a997dd1e5dabdb378ce57384aab28f96b63`。
`order` 是同一实验内的执行顺序。`sustained` 是 192 并发，未测量 CPU 时间。
`tick-sensitivity` 和 `tick-long` 分别是 160 并发的短测和持续对照。

补充实验保存在本机 `.local/acceptance/queue-friends-20261226-validation.tar.gz`。
`linux/sustained` 与 `linux/tick` 各含测量程序、原始日志与逐轮 CSV。
归档内的 `README.md` 列出复现和校验命令。两组共用上面候选进程的二进制，
独立重建测试客户端。

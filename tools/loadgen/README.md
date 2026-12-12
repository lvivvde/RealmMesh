# 本地 Login Chain 分片与 Realm Session 保持

`realm_mesh_loadgen` 使用与游戏客户端相同的 Login Chain。默认 `full` 一次入场、一次生产心跳，随后关闭 Realm Session。可选保持窗口覆盖选角阶段的心跳，不执行选角、Scene、训练或 Chat。本页只说明回环验证。云端百万 M5 仍须专项批准。

## 复现

按[测试前置条件](../../tests/README.md#前置条件)准备本机 etcd 和 MongoDB。以下命令由测试夹具创建临时数据库、密钥、动态端口及本地拓扑。无需常驻服务或共享数据库。

```sh
cmake --build --preset dev --target loadgen_core_test loadgen_integration_test
ctest --preset dev -j1 -V -R '^(LoadgenConfigTest\.|LoadgenIntegrationTest\.(FullRetains|FullCounts|FullShardCli|ShardCli))'
```

`FullShardCliReportsOnlyPublicCounters` 用 3 个机器人、2 个并发槽完成 Login Verifier、Queue Scheduler、Gateway、Realm 的真实 TLS/TCP 回环。它在测试输出中保留一行分片 JSON，另用错误凭据核对拒绝分型。启用 GoogleTest XML 输出时，全部检查通过后才会写入 `m5_shard_report` 属性。每条 CLI 选项与输出字段可以从[集成测试](../../tests/cpp/tools/loadgen/loadgen_integration_test.cpp)核对。以下为该夹具使用的参数，端口由夹具分配。

```text
--phase full --robots 3 --concurrency 2 --account-prefix robot --account-start 0
--polling client --ramp-seconds 0 --duration 20
--realm-hold-ms 1200 --heartbeat-interval-ms 300
--report-json --run-id local-m5-smoke --shard-id 0
--login-verify 127.0.0.1:<login_port> --queue 127.0.0.1:<queue_port>
--gateway 127.0.0.1:<gateway_port>
```

## 参数与时间

- `--account-start N` 为首个十进制后缀，账号为 `<prefix>-N` 到 `<prefix>-(N+robots-1)`，含两端。后缀须在 uint64 范围内。显式起点（含 0）或保持窗口都禁止 `--accounts` 非零。跨进程须统一前缀、事先核对各区间互不相交。旧命令未给起点、未开启保持时，仍可按 `i % accounts` 复用账号。
- `--duration` 是从本进程启动负载到登录截止的秒数，包含爬坡。未在截止前起跑的机器人计入跳过。使用 `--account-start` 或正保持时长时，机器人 1–100000，并发槽 1–256，爬坡和登录时长各 0–86400 秒。0 秒只验证跳过行为。
- `--polling client` 使用 Login Chain 的 Adaptive Polling。默认 `pressure` 仍按 `--poll-interval-ms` 指定的固定间隔轮询，缺省 100 毫秒。
- `--realm-hold-ms` 仅 `full` 可设为正数，取值 0–86400000 毫秒，缺省 0。启用后，登录工作线程在入场后立刻发一次心跳，成功便将会话交给主线程并释放登录槽。主线程在后续机器人登录时已经维护这些会话。所有登录工作线程结束后，再共同保持指定时长。没有存活会话时立即结束。各进程独立计时，不能据此推断全局共同在线时长。
- `--heartbeat-interval-ms` 为每次成功回包后到下次心跳的最短间隔，取值 1–10000 毫秒，默认 10000 毫秒。保持模式下单次心跳最多等 3 秒，首个心跳还受登录截止限制。窗口结束时为仍在线的会话各做一次最终心跳，所有最终探测共用窗口结束后 3 秒的截止时间。即使上一条心跳离窗口结束不足一个间隔，也要做最终检查。任一心跳失败后立即关闭会话，不重登。
- `--credential-env NAME` 从非空环境变量读取凭据。只传变量名，避免凭据进入命令行。它与本地测试用的 `--credential` 互斥。别把秘密放进运行编号、账号前缀或文件名。

## 读取报告

`--report-json` 仅用于 `--phase full`，须显式提供 `--run-id`、`--shard-id`、`--account-start`。公开标识只允许 ASCII 字母、数字、下划线和短横线，运行编号长 1–64，账号前缀长 1–32，默认 `robot`。分片编号为 uint64。成功、失败或跳过都向标准输出写单行 JSON，版本 `schema_version=1`。全部完成返回 0，有失败或跳过返回 1，参数错误返回 2 且不发送请求。不要把进程异常、缺报告或未匹配的报告当作零失败。

| 口径 | 字段与核对方式 |
|---|---|
| 分片身份 | `run_id`、`shard_id`、`account_prefix`、`account_start`、`robots`。不输出账号明细、凭据、Token、端点或服务端原始指标。 |
| 流量 | `phase`、`polling`、`concurrency`、`ramp_seconds`、`duration_seconds`、`realm_hold_ms`、`heartbeat_interval_ms`。若改用 pressure，另行冻结固定轮询间隔。 |
| 终态 | `completed + failed + skipped = robots`。失败包括入场前失败和入场后心跳失败。已入场的全部会话满足 `realm_entered = completed + unexpected_disconnects`。 |
| 会话 | `peak_realm_sessions` 是本进程已入场且尚未检测到断开或主动关闭的会话峰值。`last_realm_entry_ms` 从负载开始算到本分片最后一次成功入场，无人入场为 0。 |
| 阶段 | `phases` 含 `verify`、`tickets`、`poll`、`attach`、`handoff`、`realm`、`heartbeat`。每项有 `attempts`、`failures`、`by_kind`、`p50_ms`、`p99_ms`、`max_ms`，无观测时值为 0、分型为空对象。重试、轮询与多次心跳会让阶段尝试数高于机器人数量。分片百分位不能求平均当作总体百分位。 |

`unexpected_disconnects` 是客户端保守计数，含连接错误、心跳超时和最终探测来不及执行。最后一种归 `realm_timeout`。它不能区分服务端主动断开和发生器调度落后。共享线程串行探测，慢连接会延迟其他心跳。每个保留会话持有连接，延迟统计在内存保留逐次样本，规模受文件描述符、内存和单线程吞吐限制。各分片峰值不能相加当作同一时刻的在线人数。

本工具沿用本地测试传输配置，未启用对端证书校验。当前客户端没有 QUIC 拨号器。测试数据使用夹具及最低凭据哈希成本，不能作为跨机器安全、生产吞吐或 M5 容量证据。保持模式复用既有 1105/1106 心跳，线格式见[协议](../../docs/protocol.md)。

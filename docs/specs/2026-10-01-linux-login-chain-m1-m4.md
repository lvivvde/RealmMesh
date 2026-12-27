# Linux Login Chain M1–M4 验收规格

状态：已实现 CI 缩减基线；专用机器容量执行需单独批准。

## 目标与边界

本规格把 #91 的 Linux 行为与 M1–M4 验收收敛为一个可重复命令：

```bash
./scripts/run-linux-login-acceptance.sh
```

它验证生产 Login Chain、`tools/loadgen`、真实 MsQuic、TLS/TCP、真实证书、
独立服务进程、服务发现、临时真实 etcd、故障关闭与恢复。M5 云端百万端到端、
真实账号/角色数据和玩法不在本规格内。

## 环境决定

自动门禁固定在 GitHub-hosted Ubuntu 24.04：gcc、epoll、官方固定版本
libmsquic、四个 `realm_mesh --service` 进程和单节点临时 etcd 位于同一主机。
报告记录内核、CPU、内存、fd 上限、revision、配置哈希、命令、重复次数与原始输出。
服务发现 lease TTL 固定为 5 秒，使 SIGKILL 后的 budget key 能在 10 秒门槛内
自然过期；publisher 仍按 `ttl/3` 续租。

CI 拓扑只绑定 loopback，报告必须说明单机范围。不要将明文 etcd 暴露到跨机器网络。
[多副本专项](../operations/queue-replica-acceptance.md)及
[入场专项](../operations/login-entry-acceptance.md)可用独立 Linux 虚拟机与双向 TLS 验收
etcd 网络复制。玩家链路、四个服务与测试 MongoDB 仍在同一台压测机。跨机器部署整条登录链
还需验证客户端对端身份及独立数据库的认证与传输。

专用容量机沿用 #32 的输入假设：64 GiB、32 核、fd 1048576。执行 10 万/百万
规模会产生显著资源成本，只能在明确批准的环境运行；共享 CI 只做确定性缩减回归，
不得把缩减结果写成生产容量结论。

## 公共测试缝

- 传输：真实 MsQuic 客户端/服务端交换一个已验签流；生产 Login Chain 同时验证
  QUIC 不支持时的 TLS/TCP 降级以及证书失败不得降级。
- 拓扑：真实 Login Verifier、Queue、Gateway、Realm 独立进程和真实 etcd。
- 负载：所有 M1–M3 机器人仍执行同一个 `framework/client::LoginChain`；不创建
  第二条压测专用状态机。
- 恢复：从外部停止服务进程或暂停 etcd，通过 readiness、再次 Full 登录、持久化
  Queue Number 与 Admission Grant 单次消费观察结果。

## 门槛

| 级别 | CI 缩减输入与硬门槛 | 专用环境目标（#32） | 重复 |
|---|---|---|---:|
| Transport | 真实 QUIC 帧交换；TLS/TCP 竞速降级；真实 CA；错误证书不降级 | Gateway 与 Realm 两段候选路径 | 3 |
| M1 | 100 Gateway Session 保持 5 秒；至少两个管线阶段同时非零；attach P99 不超过 `max(同负载基线 P99, 1ms) × 5`；fd 不增长 | 10 万混合水位 30 分钟；内存 ≤3 GiB；P99 不漂移；零 fd/OOM | 3 |
| M2 | 250 robots、64 并发、25 秒；至少 248 handed-off；拉取失败率 <1% | 10 万 robots 在 60 秒内 handed-off | 3 |
| M3 | 10000 次耐久取号 + 2000 个 progress 客户端；成功率 ≥99.9% | 百万取号；源站 ≤5000 QPS；缓存命中 ≥99% | 1 |
| M4 | SIGKILL Gateway 后 budget key 移除与重建 ≤10 秒；SIGKILL Queue 后冷恢复 ≤30 秒且真实 etcd `released_number` 不回退；Grant 不重复消费；etcd 故障 readiness 收敛 ≤10 秒 | 同门槛在 staged 拓扑执行 | 1 |

M3 的 CI 缩减输入只在 Linux 以上表规模执行；macOS（开发基线与 CI 的 `macos`
job）把同一用例缩到 5000 次取号 + 1000 个 progress 客户端，成功率门槛仍是
≥99.9%（#104）。macOS 档只防回归，不替代 Linux 门槛。

M2 每轮分别记录 Queue 逐号提交、批量提交和默认 20 Hz 独立进程 HTTPS 取号的速率。
存储层两组各发 1700 个新号码，批量组另记事务数。Linux 进程组用 160 个并发客户端
各发 16 项请求。第一种每条 TLS 连接流水发送 16 项，第二种每项单独建立 TLS 连接。
分开记录确认速率和每条连接耗时的 P50、P99，核对号码连续、流水线应答顺序和重启后的
原号找回。各组都须在持久确认后应答。
约 1700 个新号码/秒是对照目标，报告保留实测差距，不设置跨机器的固定速度门槛。
M3 仍独立验证大批量取号和进度查询的成功率。

[Queue 多副本专项](../operations/queue-replica-acceptance.md)单独操作一个活动 Queue 和三个有投票权的 etcd 进程，另设单成员对照。复查每号新建 TLS 连接时的持续确认速率、原号找回、选主、少数派拒绝和指定版本的副本哈希。专项结果按[实际拓扑](../research/queue-replicas-2026-12-26.md)报告，不替代 M1–M4 的登录链验证。

[实际入场专项](../operations/login-entry-acceptance.md)沿用缩减版 M2 的人数、并发和登录时限，额外使用互不重叠的账号、真实凭据成本和 Realm Session 保持。按 Gateway 已入队的 Handoff 命令、Realm 实际入场、已认证心跳与客户端应答分别统计。[跨虚拟机记录](../research/queue-vm-entry-2026-12-26.md)单列正常、故障和分批启动结果。

## 报告与 CI

Linux CI 在全量 `ctest` 通过后运行验收脚本，并始终尝试上传：

- `<构建目录>/acceptance/linux-login-chain-m1-m4.md`
- `<构建目录>/acceptance/linux-login-chain-m1-m4.log`

（构建目录取 `--preset` 所选预设在配置期记录的真实 binaryDir,默认 `dev` 即 `build/dev-ninja`;#122、#123。）

任一分组失败、报告缺少度量标记或 Linux 专属 QUIC 测试不存在，脚本返回非零。
报告中的 PASS 只表示上述 CI 缩减门槛；专用容量目标必须由单独报告声明输入规模、
硬件、拓扑、配置和原始输出后才能接受。

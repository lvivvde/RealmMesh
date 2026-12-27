# M5 本地准备与批准清单

[#94](https://github.com/lvivvde/RealmMesh/issues/94) 跟踪云端百万登录。当前可做的验证有两项。其一是用隔离夹具核对从 Identity Token、Queue Number、Admission Grant、Gateway Handoff 到 Realm 入场、保持与断开计数的真实回环。其二是离线划分账号区间、冻结本地输入、核对分片结果。两项都不访问云服务。云端各轮次、故障演练和费用仍待专项批准。

另有[实际入场链路专项](login-entry-acceptance.md)，用隔离 MongoDB、真实额度、独立服务、
多分片和可选的跨虚拟机 etcd 验证入场与保持。可用它选择分片大小和起跑曲线。
本地成绩不能推断云端百万登录容量。

在[单来源实测](../research/queue-vm-entry-2026-12-26.md#实际入场)中，250 个账号立即启动会触发 Gateway 限流。10 秒窗口三轮共出现 4 次 Attach 失败，11 秒、12 秒窗口各三轮都在 25 秒内完成入场，没有 Attach 重试。

1024 和 2048 个账号分别使用 32、64 个分片，每片保持 32 条连接。2048 人同启组每片保持 60 秒，三轮连续采到全员在线 57.85 至 58.42 秒。Realm 文件描述符峰值达 2061。规划更多连接时应分别核对入口来源、分片起跑节奏、每片能否在三秒内完成最终心跳、文件描述符余量和全员在线的共同时间窗口。即使全员完成也要单独检查 Gateway 超预算帧和两份准入额度的发布失败次数。

[4096 个账号的错峰对照](../research/queue-vm-entry-2026-12-26.md#4096-个账号保持-30-秒)用 64 个分片、54 毫秒间隔和 218 秒起跑窗口。第一组三轮都完成了每人 30 秒保持，实际连续采到所有人共同在线 25.82 至 26.19 秒。[修正准入凭据到期处理后的复测](../research/queue-vm-entry-2026-12-26.md#准入凭据到期修正后的入场复测)也全部完成，三轮连续全员在线 24.72 至 26.33 秒。相同方案在 [4 GiB VPS 回环](../research/queue-vm-entry-2026-12-26.md#vps-上的真实入场与会话保持)三轮只有 2624 至 2758 人完成。应先按目标机器的真实凭据成本校准验证速率，再确定起跑窗口。验证这一级别的并发时，要为 Realm 连接之外的文件描述符留出余量，并确认整轮仍在 Admission Grant 有效窗口内。

同一台 VPS 的 [2048 人对照](../research/queue-vm-entry-2026-12-26.md#vps-登录验证繁忙与起跑节奏)保留了 4 个登录验证工作线程和原凭据成本。设置 208 秒登录时限、188 秒起跑窗口，配合相邻分片 63 毫秒错峰，三轮全员完成且无验证重试。校准时先按[现有参数](login-entry-acceptance.md#4-gib-vps-的起跑节奏)跑一轮，再对照登录尝试数与真实服务端验证繁忙次数。每次只调整一个参数。[2560 人组](../research/queue-vm-entry-2026-12-26.md#vps-2560-人连续三轮)三轮都完成了每片 30 秒保持，最晚一轮接近全局时限，第二轮记录了 Gateway 和 Realm 各一次额度发布失败。做容量规划时应单独评估登录余量和额度发布可靠性。

## 复现实测和对账

先按[测试说明](../../tests/README.md)配置本地依赖。下例在仓库根目录使用 `dev` 预设，保留原始 XML、分片、摘要和输入清单。若使用 `dev-make`，同时替换预设名与构建路径。运行前检查 `git status`，不要在收集证据期间修改源码。

```sh
set -eu
out="$(mktemp -d)"
tool=tools/loadgen/m5_plan.py
cmake --preset dev
cmake --build --preset dev --parallel 2 --target loadgen_integration_test
binary=build/dev-ninja/bin/realm_mesh_loadgen
python3 "$tool" freeze --run-id local-m5-smoke --robots 3 --shards 1 \
  --input loadgen="$binary" --output "$out/plan.json" > "$out/plan.sha256"
GTEST_OUTPUT="xml:$out/smoke.xml" ctest --preset dev -j 1 --output-on-failure \
  -R '^LoadgenIntegrationTest\.FullShardCliReportsOnlyPublicCounters$'
python3 - "$out/smoke.xml" > "$out/0.json" <<'PY'
import sys
import xml.etree.ElementTree as ET
case, = ET.parse(sys.argv[1]).findall('.//testcase[@name="FullShardCliReportsOnlyPublicCounters"]')
prop, = case.findall('./properties/property[@name="m5_shard_report"]')
print(prop.attrib['value'])
PY
python3 "$tool" reconcile --manifest "$out/plan.json" --sha256 "$(cat "$out/plan.sha256")" \
  --input loadgen="$binary" "$out/0.json" > "$out/summary.json"
cat "$out/summary.json"
```

`freeze` 按余数优先给低编号分片多分一个账号。全局前缀一致，十进制后缀从 `--account-start` 起连续分配，区间左闭右开，分片从 0 编号，各分片不得再用 `--accounts` 复用。默认参数与上面的三账号夹具一致，见[分片参数](../../tools/loadgen/README.md)。清单已存在就拒绝写入。它记录 Git 提交、树、已跟踪差异的 SHA256 和每个 `--input 名称=文件` 的内容 SHA256。未跟踪文件不在 Git 差异内，所用二进制、脱敏后的实际配置等必须逐个传入。原文件由操作者保管，清单只记录别名和摘要，绝不传入口令、私钥或其导出。用于回环的默认 run ID 可复现，正式归档必须单独分目录并使用唯一批次号。

`reconcile` 重新核对清单摘要、源码、同名输入和每个分片的参数、账号、终态、七个阶段的计数、失败分类、延迟次序与心跳。报告顺序任意，每片恰好一次。退出码 2 表示输入无效或证据不全，1 表示存在失败或跳过，0 表示该组分片全部完成。后两者输出各分片摘要和总计。分片内的百分位不能平均，分片峰值不能相加当成全局同时在线值。一次重试成功可能仍有失败尝试，需单看每阶段计数。`local_complete` 只表示账目一致且机器人全部完成，无法证明凭据、身份、机器时钟、请求曲线或云端容量。原始报告与清单要保存在独立可信位置，哈希无法证明来源。

## 仅计算区间

以下命令只生成 40 段各 25,000 个连续账号的计划，不连接服务、不建账号、不发请求。分片数是示例。工具按线性爬坡起跑，登录槽会受排队时长限制。保持窗口从本片所有登录任务结束算起，各分片起止时间不同。

先用小规模轮次校准[每片保持能力](../../tools/loadgen/README.md#保持与收尾)。常规心跳串行发送，收尾时才复用登录工作线程并行探测。每片所有连接共用该片保持窗口结束后的 3 秒。若慢连接占满所有收尾槽，未发出的最终探测也计入 `realm_timeout` 和 `unexpected_disconnects`，不能直接折算为实际掉线率。结合分片 CPU、心跳耗时和文件描述符余量选定每片人数，调整登录槽数时同步核对总登录并发。当前尚未验证大规模调度。

```sh
python3 tools/loadgen/m5_plan.py freeze --run-id offline-p2-example \
  --robots 1000000 --shards 40 --account-start 0 --account-prefix robot \
  --concurrency 256 --ramp-seconds 300 --duration 600 \
  --realm-hold-ms 1800000 --heartbeat-interval-ms 10000 \
  --output "$out/p2-plan.json"
```

## 跨机前必须补齐的证据

| 范围 | 需要冻结或验证的内容 |
|---|---|
| 入口与拓扑 | 明确厂商、区域、配额、时钟误差、故障域、公网边界、LB 连接与源端口余量、CDN 缓存键与实际命中率。确认仅测 TLS/TCP，还是另需 QUIC 客户端。 |
| 连接与身份 | 当前回环适配器关闭对端证书验证，禁止直接跨机使用。先验证证书链、主机身份、过期和错误签发者拒绝。etcd 须启用跨机 TLS 与客户端认证，MongoDB 须有独立受控副本集、TLS 和认证。按[切换手册](admission-cutover.md)核对 kid、部署、有效窗和消费前缀。密钥仅记录受控引用与版本。 |
| 数据 | 按分片离线生成唯一账号清单，校验区间、唯一索引、数量及抽样读回。记录 Argon2 参数、导入工具、数据分布与初始状态的脱敏摘要。独立命名空间、独立清理清单，禁止使用开发共享库。初始化不计入窗口。 |
| 发行与输入 | 记录审批人、UTC 窗口、镜像、源码归档、依赖、实际二进制、各实例合并配置和故障时间线的不可变引用、字节数及 SHA256。变更后换 run ID。 |
| 负载与观测 | 先校准登录槽和心跳调度，再批准突发曲线、重取原号比例、稳态时长与是否另测选角及 Scene 样本。对齐客户端分片、服务日志、Prometheus、CDN 与账单的 UTC 时间轴。保留原始直方图和计数，记录源站 QPS、放行水位、入场和活跃 Realm Session、非预期断开、CPU、RSS、fd 及缺样。 |
| 回收与预算 | 按每类节点数量 × 小时 × 已核单价，加磁盘、跨区、LB、CDN、日志、备份和税。每级单独审批硬上限，明确值守、止损、TTL、自动回收、账单核对和证据保留期。所有金额与止损线以本轮授权为准。 |

候选容量按批准目标反推。100 万人 600 秒内放行至少需要平均 1667 人/秒，开发配置每 2 秒 3000 人只有 1500 人/秒。Queue Scheduler 保持单活带冷备。若 300 秒内完成认证，按约 3334 次/秒除以实测单台认证能力，再加余量。Gateway 水位按放行率乘 Fetching 与 Handoff 驻留时长估算。Realm 实例数按总连接数除以实测安全水位向上取整并预留故障余量。etcd 和 MongoDB 都要验证三成员部署在目标读写率下的延迟和恢复能力。禁止据此改开发默认值或推断已达标。

建议分 P0 一万、P1 十万、P2 百万逐级批准和验收。先在 P0 检验证书、配额、监控与回收，在 P1 校准每实例吞吐、时延、观察时长和费用，通过后再冻结 P2 的入场比例、失败分类、恢复秒数和断开率。分别记录无故障基线和每个获准的实例退出、主节点切换、链路中断、缓存失效场景。每轮核对位次找回、放行单调、Grant 单次消费、已建立会话和恢复后的准入。出现重复消费、越权、数据回退或费用触及止损线立即停止，观测缺失时结果无效。保留失败及成功的全部原始证据、账单和归档 SHA256。未取得上述授权、环境与实测前，#94 保持开放。

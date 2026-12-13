# 玩家数据请求截止（#186）

Realm 已在角色列表、建角、选角、训练、送信、换装与补给兑换上实施统一截止。
这些操作共用 `RealmCharacterStore` 和同一个有界工作池。组队动作由帧线程处理，Scene 与 Chat 有独立队列。
启动时的 schema 初始化、Lua 首次导入、Login Verifier 口令校验、Gateway 准入复核和 Scene 的跨服务流程分别遵守自己的预算。
[ADR-0011](../adr/0011-mongodb-authoritative-player-data.md) 规定的 majority + journal 写关注和 majority 读关注保持不变。

## 总预算

| 配置 | 默认值 | 约束与用途 |
| --- | ---: | --- |
| `realm.data_request_timeout_ms` | 6000 | 从受理到释放本地请求资源并形成结果的总预算，最多 60000 毫秒 |
| `realm.data_cleanup_reserve_ms` | 1000 | 总预算内预留的进程回收时间，必须为正且小于总预算 |
| `realm.data_workers` | 4 | 可同时执行数据库工作的线程数，限制并发工作进程数 |
| `realm.data_capacity` | 256 | 工作池中等待、执行或等待帧处理的任务总数上限 |
| `realm.max_pending_per_session` | 16 | 单会话在途与排队中的请求总数上限 |

两个时间字段必须是正整数。升级时仍识别旧的 `create_timeout_ms`、`create_cleanup_reserve_ms`，
按对应的统一预算解释。一个时间字段同时指定新旧名称时拒绝启动。
建议客户端单次尝试预留至少 12 秒，并在自定义服务端预算后相应调整。
实际客户端网络收包、服务端接收完整帧之前的握手与传输时间不计入请求预算。

已进入游戏的会话再次建角时，在检查排队上限和启动计时之前直接返回 `3003`。
Realm 受理已解码的已认证请求时记录一次单调时钟。依赖前一条请求结果的阶段检查仍按会话顺序执行。
总截止 `D = accepted_at + data_request_timeout_ms`，工作截止 `D_work = D - data_cleanup_reserve_ms`。
会话等待、顶替后的同角色写入等待、工作池排队、spawn/exec、IPC、冷连接、数据库操作和重试共用 `D_work`。
排队过期后撤回并回 `3010`，不访问数据库。先回收过期队列容量，再判断新请求是否因满载而回 `429`。
同步驱动调用到期时，父进程终止并等待子进程退出，再释放工作者并形成一次结果。
下一可调度帧将结果交给出站机制。操作系统暂停、线程长时间得不到调度和网络送达时间没有实时保证。

## 存储预算

`MongoPlayerDataOptions` 对应 `player_data` 配置。直接调用存储时，池等待与取得客户端后的事务执行是独立阶段。
Realm 隔离进程会按启动时的剩余工作时间收紧下列表中的阶段上限，任一阶段都不能延长父进程持有的绝对截止。

| Lua 字段 | 默认毫秒 | 范围 |
| --- | ---: | --- |
| `server_selection_timeout_ms` | 2000 | 选主 |
| `socket_timeout_ms` | 2000 | 单次套接字读写 |
| `write_concern_timeout_ms` | 2000 | majority + journal 的 `wtimeout` 和事务的 `maxCommitTimeMS`，不得长于套接字超时 |
| `transaction_timeout_ms` | 5000 | 事务体、编号冲突后的重试与提交重试共用的操作间预算 |
| `pool_wait_timeout_ms` | 2000 | 连接池等待，映射到 `waitQueueTimeoutMS` |

开始新事务时，写关注等待和 `maxCommitTimeMS` 同时取配置及剩余事务时间的较小值。
操作之间检查原截止，剩余不足 1 毫秒时不向驱动传入零超时。提交重试保留驱动的 majority、unpin 和内部网络重试。
提交结果尚未变成未知时，`TransientTransactionError` 才能触发事务体重跑。
一旦出现 `UnknownTransactionCommitResult`，只可再次提交同一事务。再次提交仍无法确认时，
即使错误标签变为瞬态，也必须保留未知结果。

## 进程隔离与结果

[基线探针](../research/player-data-request-deadline-186.md) 记录了同步调用可超过操作间预算的现象。
固定依赖 mongo-cxx-driver 4.6.0 和 mongo-c-driver 2.5.5 的公开接口不能统一中断在途读写、重试、
abort 与会话析构。仅收紧套接字或 `maxTimeMS` 无法覆盖整次请求。按
[ADR-0019](../adr/0019-isolated-character-creation.md)，首个建角切片已经扩展至整个 Realm 角色数据队列。

父进程持有绝对工作截止，通过[私有协议](../protocol.md#角色数据工作进程-ipc186)传给同机子进程。
子进程通过独立驱动池访问同一数据库，只读校验副本集和 schema。
发生通道断开、收到多余数据或超时时，监视线程终止本进程。正常发送回复后也直接退出，
避免池析构发起新的网络等待。父进程等待实际退出，操作系统回收进程持有的客户端与监视资源。
会话只结算当前任务编号。关闭或顶替后旧结果丢弃，旧任务回收后应唤醒等待同一角色的新会话。

本地回收无法撤销已经发给 MongoDB 的写入，也无法确保远端事务锁立即释放。
`3010` 保留原会话阶段。建角按原名字查询，选角可重新选择同一角色，训练按原序号重试。
送信与换装沿用原动作或目标状态，兑换重发原目标总数。Scene 写按原命令与版本回读。

## 验收矩阵

故障只注入测试夹具独占的本机副本集。连接阻塞时间有限，测试本身另有客户端兜底截止。
[测试入口](../../tests/README.md#角色数据进程隔离186)列出构建目标和筛选命令。

| 场景 | 公开验收入口与断言 |
| --- | --- |
| 会话及工作队列过期 | `RealmSessionsTest` 观察出站结果、请求编号和容量复用。过期建角无写入，过期训练不发奖 |
| 单客户端池耗尽 | `PlayerDataPoolTest` 等待真实读取占用唯一客户端，确认第二个读取有界失败，归还后可再次借用 |
| 全部工作者及客户端阻塞 | `RealmWorkerSaturationTest` 将工作者和容量都设为 2，每个工作进程池上限为 1。两轮同时阻塞，每轮观察两个进程都被回收，第三轮再次同时占满并成功 |
| 列表、选角、训练和换装中途阻塞 | `RealmTransactionFailureTest` 确认在预算加调度余量内收到 `3010`、没有残留工作进程，原会话仍可用 |
| 提交确认持续失败 | `PlayerDataTransactionTest` 先丢失提交确认再注入瞬态提交错误。`RealmDefaultDeadlineTest` 沿用生产预算，客户端在 6 秒内收到 `3010`。`RealmTransactionFailureTest` 核对按原名字找回、选角提示和同序号训练只发一次奖励 |
| abort 阻塞或提交断网 | `RealmTransactionFailureTest` 用同名创建触发真实 abort 并阻塞。`PlayerDataRetryFailureTest` 验证断网、持续冲突和故障解除后的恢复 |
| 多次短操作累计超时 | `RealmShortReadTest` 至少两次短读累计耗尽选角预算，确认收到 `3010`、原选角状态不变且可重试。`PlayerDataTransactionTest` 核对连续编号冲突共用原事务预算，达到截止即停止重试 |
| 冷连接、选主、认证与 TLS | `RealmColdConnectionTest` 暂停专属后端并阻塞 SCRAM 认证。`RealmWorkerTest` 等到 TLS 握手首帧而不回复，核对工作进程及时退出 |
| 父端断开和无效帧 | `RealmWorkerTest` 覆盖通道关闭、第二帧残片、错误版本、长度、过期和超长截止 |
| 会话关闭或顶替 | `RealmSessionsTest` 确认旧结果不发布到新会话，撤回旧排队写后新会话可以重新选角 |

`InFlightOperationHonorsRequestDeadline` 按同一建角请求编号核对故障日志。服务端从受理起测量
`deadline_released_us` 和 `deadline_outbox_us`，分别对应进程回收完成与出站调用完成，
回收必须先完成。`deadline_elapsed_us` 由客户端从发起请求起测量，涵盖网络往返。

排队及并发用例另有三个观测点。`queued_outbox_us` 来自会话的出站接口，
`round_N_reaped_us` 来自独立进程列表，`round_N_observed_us` 来自客户端收到本轮最后一个结果的时间。
三者属于不同观测，进程列表的采样间隔和帧调度也会计入相应读数。

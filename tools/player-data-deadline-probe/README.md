# 玩家数据驱动截止探针（#186）

实验工具，不进入产品构建，也不是完整请求截止的验收。只使用固定 C 驱动的公开 API，
每个场景启动独占的本地单成员副本集，结束时退出并回收所有子进程。
不接受外部 MongoDB URI，不访问共享开发库。使用已完成构建的 Ninja 预设：

```sh
python3 tools/player-data-deadline-probe/run.py \
  --build-dir "$(./scripts/build-dir.sh --preset dev)" \
  --output build/validation-186/driver-probe
```

Linux 若 MongoDB 不在 PATH，增加 `--mongod /绝对路径/mongod`，也可设置
`REALMMESH_MONGOD_BINARY`。需 Python 3、Ninja 和该构建目录的编译工具链。
runner 从 `compile_commands.json` 和 Ninja 获取已有 MongoDB 初始化器的编译/链接参数，
只替换输入输出，复用固定版本的静态库；不修改 CMake、FetchContent 源码或产品二进制。
产物、各副本集日志与 `results.json` 均保存在指定输出目录。

| 场景 | 问题 |
| --- | --- |
| sequence | 三次各阻塞 150ms 的操作能否累加超过一个 250ms 请求预算？此处没有假装给驱动设置该请求预算 |
| abort | 设置 100ms socket 超时后，显式 abort 实际等待多久？ |
| destroy | 相同条件下，未结束事务的 session 析构实际等待多久？ |
| commit | 相同条件下，带内部重试的提交实际等待多久？ |
| isolated | 已准备的独立进程能否在 250ms 等待后被 kill 并 wait 回收？ |

`abort` 的 `operation_ok=true` 只表示公开 API 返回 true；驱动忽略 abort 命令错误，
不能解释为远端事务已成功取消。`destroy` 的 true 仅表示析构返回。
`ping_recovery` 仅验证客户端还能发送 ping，不证明冲突业务写入已恢复。

隔离进程实验从它输出 READY 后计时；READY 在调用阻塞 find 之前，未使用服务器
`waitForFailPoint` 确认已经进入阻塞点。因此它证明的是已准备子进程的退出/回收成本，
不是冷启动耗时、远端操作取消、完整 RPC 截止或工作进程池的正确性。
MongoDB 远端可能继续执行；进程隔离不能证明回滚。

退出码 0 表示实验执行成功，不表示候选架构满足生产验收。数值需要结合
[能力验证记录](../../docs/research/player-data-driver-deadline-186.md)解读。

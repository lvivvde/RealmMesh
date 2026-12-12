# #186：完整请求截止的失败探针

日期：2026-11-16。基线：`71bc32f19222fe3d0d3efe4eff5c9e7e9e36edb6`。
平台：macOS ARM64，本机构建启用 QUIC；本探针的 Realm 链路使用 TLS/TCP。
本记录保存当时基线的失败证据。后续的建角实现见 [ADR-0019](../adr/0019-isolated-character-creation.md)。

## 可重复的失败

复用独占 MongoDB 的 `RealmTransactionFailureTest`，真实登录后对建角首个
`findAndModify` 注入每次 1500ms 的阻塞，事务预算保持 250ms，客户端截止为 3s。
拟定请求门槛为 250ms 加 500ms 测试调度余量；该门槛是新设计探针，
不是声称已有 `transaction_timeout_ms` 配置承诺完整 RPC 截止。

| 实验 | 结果 |
| --- | --- |
| 单次阻塞，默认 socket/write concern 2000ms | `3010` 返回耗时 1560.93ms；仅时间断言失败，后续恢复通过 |
| 同一实验重跑 | 1572.19ms；同样仅时间断言失败 |
| 只把 socket 改为 100ms | 配置校验拒绝启动；不能用于推断数据库执行行为 |
| socket/write concern 都改为 100ms，单次阻塞 | 在门槛内成功，拒绝断言失败；一次故障可被事务重试恢复，不能把成功当作超时故障 |
| socket/write concern 都为 100ms，持续阻塞 | `3010` 与时间断言通过；解除故障后立即建角失败，恢复断言不通过 |
| 持续阻塞，恢复默认 socket/write concern 2000ms | 1572.97ms；仅时间断言失败，后续恢复通过 |

最终保留的 [探针补丁](player-data-request-deadline-186.patch) 使用持续故障，
排除一次性故障被合法重试恢复的干扰。每次阻塞有限，RPC 客户端也有截止，
随后关闭故障并经真实列表/建角检查恢复。补丁不改变生产代码。
默认测试源码已恢复，未把已知失败探针或禁用测试加入 PR #192。
恢复后重新构建 `realm_journey_test`，既有 `CommitFailureReturns3010AndRecoversByName`
及 MongoDB 准备/回收共 3/3 通过（CTest 5.97 秒）；探针补丁的 `git apply --unidiff-zero --check` 通过。

这些结果支持“当前操作间预算不能中断在途读写”。缩短阶段超时虽改变响应时间，
没有证明资源全部释放，也没有证明远端事务已结束；恢复失败的具体服务端原因尚未单独定位。
不能从这里推导所有故障都在 1.57 秒内结束，或把 100ms 配置推荐到生产。

## 复现

在当前检出目录导出探针和基线快照。MongoDB 与 etcd 的前提见 [测试说明](../../tests/README.md)。
脚本中的 `ctest` 预期失败，检查 `elapsed < 750ms` 的断言后再撤回探针。下列操作只修改临时快照。

```sh
probe_dir="$(mktemp -d)"
cp docs/research/player-data-request-deadline-186.patch "$probe_dir/probe.patch"
git archive 71bc32f19222fe3d0d3efe4eff5c9e7e9e36edb6 | tar -x -C "$probe_dir"
cd "$probe_dir"
git apply --unidiff-zero --check probe.patch
git apply --unidiff-zero probe.patch
cmake --preset dev
cmake --build --preset dev --target realm_journey_test --parallel 2
ctest --preset dev -R '^RealmTransactionFailureTest.InFlightOperationHonorsRequestDeadline$' --output-on-failure
git apply --unidiff-zero -R probe.patch
cmake --build --preset dev --target realm_journey_test --parallel 2
```

单个后续成功不能证明全部工作者和池客户端回收。
正式实现须补齐 [设计验收矩阵](../specs/player-data-request-deadline.md#验收矩阵)。

## 代码与依赖证据

- `game/common/src/player_data_store.cpp`：`create_character` 先获取池客户端及 session，
  再进入 `run_transaction`；后者从事务开始单独计时，只在操作间检查，abort 同步执行。
- `game/realm/src/realm_sessions.cpp`：`RealmSessions::submit` 将业务 job 交给有界工作池，
  没有请求绝对截止参数；只在完成时将异常映射为数据不可用。
- 固定 C++ 驱动的 `client.hpp` / `client_session.hpp` 与 C 驱动的
  `mongoc-client.h` / `mongoc-client-session.h` / `mongoc-uri.h` 中，
  未找到可直接用于该调用链的公开请求级截止/取消接口。
  C 层的 `mongoc_client_set_sockettimeoutms` 不能代替整个请求预算。

图项目为隔离工作树 `RealmMesh-186`，记录 generation `2026-11-14T14:22:24Z`。
相关图查询已分页至末尾；覆盖检查指出 store 文件元数据变化及头文件/Realm 模板局部解析缺口，
上述判断改由精确源码核对。依赖源码不在索引范围，直接检查固定依赖。
这些是针对本切片的证据，不是全库或所有驱动版本的穷尽证明。

## 交付边界

本次交付为总预算设计、可运行红测与对照证据。没有新增生产配置、驱动扩展或取消机制，
未运行新一轮双平台全量；PR #192 的既有双平台通过记录仍只证明其原范围。
实现完整截止前先满足设计中的驱动能力门槛；若需进程隔离或维护驱动扩展，应先单独形成
可审查的架构决定和生命周期原型。#186 保持打开。

[失败断言及两端驱动结果](assets/player-data-deadline-186.json)随仓库保存，文件 SHA-256 为 `8a8b46e2cb9dc0efd7abb8b168acee4791d0e4fc631943079778ad6568293c0a`。

原始日志位于实验目录 `build/validation-186/`，其中包含机器路径和运行时信息，保留在本地。
下面列出六个原始文件的 SHA-256。

- `deadline-probe-red.log`：`e9a24fcc2c31e05cc510b4b02cf38007c8390a7138f100d00e26eec28c08ceb3`。
- `deadline-probe-red-repeat.log`：`a7ba6fd09f0236cef2767ab0c9402c0048b1951cabceca6d6d6f0b1bdfd03028`。
- `deadline-control.log`：`4bdaff156a617a19041fb194fd95c44c220a35d9727f2c3a026923199aa75bde`。
- `deadline-control-valid.log`：`837263867f6476ee33a122e3de3a4ea102ed59316860525166dfd5287c6291eb`。
- `deadline-control-persistent.log`：`b46c4df4415416e3f49a5f53dd256e18db287337515942fb271bb8eb78a25c83`。
- `deadline-persistent-red.log`：`e1b99e915bfbfc479f996147cab6c7162dc9c9b979c0acaa302eb57bf407f19a`。

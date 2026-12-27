# 测试

**新功能的测试一律进本目录**,按下表归置;注册与标签约定由 `tests/cmake/test_helpers.cmake` 统一保证。

## 归置约定

| 测试什么 | 位置 | 注册方式 | 标签 |
|---|---|---|---|
| C++ 单元测试(进程内,不占端口、不拉进程) | `tests/cpp/<与源码树同路径>/` | `realm_add_gtest` | `unit`(缺省) |
| Lua 业务模块测试 | `tests/lua/<模块>/` | `realm_add_lua_test` | `unit;lua`(缺省) |
| `configs/*.lua` 加载冒烟 | `tests/cpp/framework/service_host/configs_load_smoke_test.cpp` | 随 C++ 单测走 | `unit` |
| 脚本级/跨进程集成测试(bash 驱动真实脚本与 `realm_mesh`,占真实端口) | `tests/scripts/` | `tests/cmake/dev-services-tests.cmake` 的模式(`add_test` + `RUN_SERIAL`) | `integration` |
| C++ E2E/占端口用例 | `tests/cpp/`(目标内) | `realm_add_gtest … LABELS integration` | `integration` |
| CMake 配置期契约(`cmake/*.cmake` 模块的分支，可能拉起子 `cmake` 配置小工程) | `tests/cmake/*_test.cmake` | `tests/cmake/<契约>-contract.cmake` 里 `add_test` 跑 `cmake -P`,由 `tests/cpp/CMakeLists.txt` 引入 | `integration` |

- 分类标签只有两个:`unit` / `integration`,Lua 套件另带的 `lua` 只作筛选;分类约定见根目录 `GLOSSARY.md` 的 Testing 词目，注册逻辑见 `test_helpers.cmake`。
- 新增测试必须带标签:常规 GTest / Lua 套件用缺省即可;**占用固定端口或拉起 `realm_mesh` 的目标必须显式 `LABELS integration`**,否则会混进快速子集抢端口。
- 配置脚本不在 Lua 侧测:真实加载路径在 C++(`LuaRuntime` 沙箱 + `LayeredConfigLoader`),由 `configs_load_smoke_test` 覆盖;Lua 测试的火力留给业务逻辑模块(地图 #15 / 调研票 #16 的边界结论)。

## 运行方式

从仓库根目录运行 `./scripts/test-fast.sh --list-targets`，按当前 CMake 配置列出可传给 `--target` 的 Unit 目标，每行一个。查询只执行配置，配置日志输出到标准错误。使用自定义预设时加 `--preset NAME`。

例如，验收“Lua 热更失败后仍能调用旧模块”可运行 `./scripts/test-fast.sh --target lua_runtime_test --test-regex Reload`。用例中的断言见 [lua_runtime_test.cpp](cpp/framework/scripting/lua_runtime_test.cpp)。

| 场景 | 命令 |
|---|---|
| 日常编辑循环(快速子集) | `./scripts/test-fast.sh`:配置后只构建 Unit 聚合目标 `realmmesh_unit_tests`,4 路运行全部 `unit` 用例 |
| 聚焦一个 Unit 目标 | `./scripts/test-fast.sh --target lua_runtime_test`(Lua 套件用 `--target realm_lua_cli`);再收窄用例加 `--test-regex REGEX` |
| TDD 反馈环(保存即重跑快速入口) | `./scripts/test-watch.sh`(单跑一轮加 `--once`;其余参数原样转给 `test-fast.sh`)。Linux 优先 `inotifywait`(`inotify-tools`;无 sudo 时 `apt-get download inotify-tools libinotifytools0` 解到 `.tools/` 并让 `inotifywait` 能找到 `libinotifytools.so.0`),起不来时告警并回退轮询 |
| 手动快速子集 | `ctest --preset dev -L '^unit$'`(或 `-L '^lua$'` 只筛 Lua 用例、`-L '^target=<构建目标>$'` 只筛一个目标);需先构建 |
| 一键全量(构建 ALL + 全部测试，串行) | `./scripts/build.sh` |
| 仅全量测试 | `ctest --preset dev -j 1` |
| macOS 登录链验收 | `./scripts/run-macos-login-acceptance.sh`（TLS/TCP：本仓客户端没有 QUIC 拨号器，报告另记 Gateway 的 QUIC 监听是否编入；成功链默认重复 3 次，并在所选预设构建目录的 `acceptance/`（默认 `build/dev-ninja/acceptance/`）生成报告和原始日志；换预设加 `--preset NAME`） |
| Linux M1–M4 登录链验收 | `./scripts/run-linux-login-acceptance.sh`（Linux QUIC + TLS/TCP，默认重复关键组 3 次，并在所选预设构建目录的 `acceptance/`（默认 `build/dev-ninja/acceptance/`）生成报告和原始日志；换预设加 `--preset NAME`） |
| 全量兜底 | push / PR 时 GitHub Actions 在 macOS + Linux 双平台以 2 路编译、`ctest --preset dev -j 1` 跑全量(`.github/workflows/ci.yml`) |

入口共同约定(#125,决策与失败行为见 [build-test-entry-decisions.md](../docs/research/build-test-entry-decisions.md#实施记录125)):

- 都接受 `--preset NAME`(默认 `dev`)与 `--jobs N`。编译 jobs 缺省取非空的 `CMAKE_BUILD_PARALLEL_LEVEL`,再缺省取 CPU/内存预算(Linux 另计 cgroup 限额；如 8 GiB 机器 2 路，上限 8 路),每次打印 `build jobs: …`。
- 测试并行与编译并行分开。`test-fast.sh` 默认 `--test-jobs 4`,可退回 1;`build.sh` 与 CI 显式 `-j 1`,不继承 `CTEST_PARALLEL_LEVEL`。
- `test-fast.sh` 不是完整验证。阶段完成，或改了公共头、跨模块、网络、协议、存储行为时，跑 `./scripts/build.sh`。
- P6 重新冻结后的 R0/最终完整合集为 649/667 项，Unit 为 496/504 项，旧项无删除；扩展合集的计时不代表严格同合集验收。双平台配对、恢复检查与完整回退证据见[阶段报告](../docs/research/build-optimization-results.md#p6双平台最终复测与有界后续决策129)。
- `test-fast.sh` 的退出码:0 列出了目标或测试通过(有跳过时另行说明，跳过的用例不算验证);1 配置、构建失败或缺二进制，此时不运行旧二进制;2 用例失败或范围内无用例;64 用法错误或非 Unit 目标。
- CTest 的 `-L` 是子串匹配的正则，手工筛选要加锚点:不加锚点时，`-L unit` 会命中名字里含 unit 的身份标签，`-L target=foo` 会命中 `target=foo_bar`。

## 前置条件

sol2 首次配置时按原始头文件摘要应用补丁，重复配置发现已修补则保留原内容和修改时间，未知内容会让配置失败。升级版本或更改补丁时需同步核对 `third_party/sol2/patches/apply.cmake` 中的两个摘要。配置后可用 `ctest --preset dev -R '^Sol2PatchTest[.]' --output-on-failure` 对独立副本验证首次修补、重复修补和冲突拒收。

无 sudo 的 Ubuntu 24.04 可按 [README 的安装与环境设置](../README.md#无-sudo-的-ubuntu-2404) 运行
`./scripts/build.sh --preset dev-make`。缺 Ninja 时可先用 `./scripts/test-fast.sh --preset dev-make`
运行 Unit。全量 CTest 会另建 Ninja 工程。Linux 的 `DependencyIsolationTest` 用配置选定的
OpenSSL 另建私有多架构前缀，验证环境变量指定的头与库能一起编译、链接和运行，并检查
依赖 `OpenSSL::SSL` 的目标能读取该前缀下的架构专用头。

Linux 与 macOS CI 在配置前安装网页依赖，全量 CTest 会执行双人 WebSocket 用例。浏览器演示的双人协议验收复用双分片 SceneTransferJourneyTest 的隔离 MongoDB、etcd、服务证书和动态端口。先在 `tools/browser-demo` 运行 `npm ci`，重新配置并构建 `scene_journey_test`，再运行 `ctest --preset dev -R BrowserSockets --output-on-failure`。用例通过两个真实 WebSocket 完成登录、创建角色、进入同一场景与双向移动，验证同分片移动提醒、跨分片隔离和提醒合并，并核对 NPC 交互距离、训练持久化及另一玩家观察到的经验榜。设置 `REALMMESH_DEMO_PLAYWRIGHT` 为本机已安装的 playwright-core 包目录、`REALMMESH_DEMO_CHROME` 为 Chromium 可执行文件路径时，还会启动两个浏览器页面，用真实鼠标拖动摇杆，验证松手后两端停在同一位置，并覆盖点地走跑、拖动改向、注册、地图、背包和训练徽记穿戴。送信旅程还会换上星图拓片、重新登录、换回训练徽记并摘下饰品。观察窗口通过排行榜独立核对每次换装。补给兑换用例在真实 Realm 和 MongoDB 上核对靠近教官、徽记预留、同一目标的重放和并发请求。浏览器操作覆盖兑换按钮、背包堆叠、重新选角以及另一账号的物品隔离。组队用例还核对成队时的饰品、跨场景换装与摘下、离队后队友资料的清除，以及跨场景会合后双方可见的入口坐标，以及队友换场或队伍解散后旧会合请求被拒时的落点。第三名角色用于检查邀请提醒只发给已订阅的受邀窗口。队友换装用例还分别检查跨场景订阅、关闭面板与离队后的提醒。固定网页时钟用例验证已有请求在途时，应答已携带新饰品便直接更新页面，也能保留会合失败的错误反馈。浏览器夹具还读取自身 Realm 的指标，核对五秒校准到期后的普通移动、有连续事件和无新事件的观察请求，并逐条检查后继请求的应答。

- **etcd 二进制**:跨进程集成用例(`new_chain_flow_test`、`realm_journey_test`、`loadgen_integration_test`、`DevServicesScriptTest.*`)会各自拉起一个**真实单节点 etcd** —— 网关的准入消费存储是线性一致存储,attach 路径真实依赖它(ADR-0009),用假 CAS 替身去证明外部系统契约无法归因缺陷。先跑 `./scripts/install-etcd.sh`(安装到 `.tools/etcd-v3.6.14/`,可用 `REALMMESH_ETCD_BINARY` 覆盖路径);二进制缺失即用例失败并提示安装命令,不静默跳过。用例自带的 etcd 用空闲端口 + 临时数据目录,自起自停,因此**不需要**开发机上长期运行 `./scripts/run-etcd-dev.sh`,也不与它抢 2379。
- **MongoDB 二进制**:Player Data 用例(`player_data_store_test`、`scene_store_test`、`login_verify_service_test`、`realm_journey_test`、`loadgen_integration_test`、`DevServicesScriptTest.*`)会拉起**真实单节点副本集 `rs0`** —— 准入事实的 majority 读写与事务只有在真副本集上才有意义(ADR-0011),内存替身只用在不涉及存储契约的单元测试(网关拉取口、Realm 角色存储)。Linux 跑 `./scripts/install-mongodb.sh`(安装到 `.tools/`,CI 自动执行);macOS 用 Homebrew 安装 `brew tap mongodb/brew && brew trust mongodb/brew && brew install mongodb-community mongosh`。用例永远不连远程共享开发库:改写配置时会删掉 `uri_environment`,shell 里设置了 `REALMMESH_MONGODB_URI` 也不受影响。夹具按 `REALMMESH_MONGOD_BINARY` / `REALMMESH_MONGOSH_BINARY` → PATH → `.tools/` 的顺序查找,缺失即失败并提示安装命令。完整 CTest 通过夹具依赖共享一个真实 mongod，GTest 与每条 `DevServicesScriptTest.*` 使用独立库名；独立运行时仍自启实例。它们都用空闲端口 + 临时数据目录，自起自停，因此**不需要**运行系统/Homebrew 的 MongoDB 服务或 `./scripts/run-mongodb-dev.sh`,也不与它们抢 27017。
- **Python 3**:编译缓存配置/原生契约与 CI 兼容键使用标准库脚本；构建入口不自动安装。Linux 开发环境、CI 及 macOS 的 Xcode 工具链都应提供 `python3`。
- **Ninja 1.11+**:构建图用例(`BuildGraphTest`、`BuildDirScriptTest.*`、`TestFastScriptTest.*`)会在临时目录里用 `dev` 预设配置小工程，验证 Ninja 门槛、原生链接池(含测试可执行文件出池)与 libsodium 安装产物(#123),因此即使主构建用 `--preset dev-make` 回退，全量 ctest 仍需要 PATH 上有真实的 `ninja`。Ubuntu `sudo apt-get install ninja-build`(无 sudo 时解到 `.tools/` 并加入 PATH),macOS `brew install ninja`;缺失即用例失败，不跳过。
- 快速子集(`test-fast.sh`、`ctest -L '^unit$'`)不拉起任何进程,无此前置条件。
- `DevServicesScriptTest.StopIsReverseOrdered`、`StopDuringProcessChecks`、
  `StopAfterInterruptedWorkerWait` 与 `StopDuringStartup` 分别验证正常逆序停止、
  连续 TERM 压力、wait 再次中断后的真实回收与就绪等待中的停止；
  同时检查 Supervisor 日志没有 trap 解析错误，管理、工作及服务进程退出，PID 与状态文件清理。
  定向压测使用 `ctest --preset dev -j 1 --repeat until-fail:20 -R '^DevServicesScriptTest\.(StopIsReverseOrdered|StopDuringProcessChecks|StopAfterInterruptedWorkerWait|StopDuringStartup)$'`。
- Linux 依赖安装脚本同时支持 x86_64 与 ARM64（aarch64），下载本机架构的固定版本
  并校验 SHA-256；无需模拟运行 x86_64 二进制。MsQuic 与 MongoDB 使用 Ubuntu 24.04
  上游构建，其他发行版版本需本机验证；CI 的 Linux 门槛仍为 Ubuntu 24.04 x86_64。
- **MsQuic**:Linux 必装(`./scripts/install-msquic-dev.sh`),缺失即配置失败。macOS 可选:`brew install libmsquic` 后重新配置即注册 `quic_transport_test`,不装则只走 TLS/TCP、不注册 QUIC 用例(ADR-0012)。CI 的 `macos` job 不装 MsQuic,QUIC 回归以 `linux` job 为准。
- **M3 冒烟规模按平台分档**:`LoadgenIntegrationTest.M3SmokeTenThousandTicketsAndConcurrentPolls` 在 Linux 跑完整规模(1 万取号 + 2000 轮询),是 M3 的门槛;macOS 缩到 1/2(5000 取号 + 1000 轮询),因为 macOS runner 承载不了瞬时上万 TLS 建连(#104)。两档成功率都是 ≥ 99.9%,规模常量 `kM3SmokeScale` 集中定义在用例旁。
  L1 与 M3 的取号响应先于帧尾指标发布；请求完成后最多等待 2 秒再核对原取号指标门槛（#124），不降低机器人数量或成功率，超时仍由原断言失败。

## 基座

- **C++**:Google Test 1.17(CMake FetchContent);注册入口 `realm_add_gtest`,用例发现 `gtest_discover_tests`,工作目录固定在 tests/cpp 构建目录。
- **Lua**:LuaUnit v3.5(FetchContent 固定 tag+SHA,单文件零依赖)+ `realm_lua_cli`(`third_party/lua` 的最小解释器目标);套件以 `os.exit(lu.LuaUnit.run())` 结尾——退出码 = 失败+错误数,0 即通过;样例结构见 `tests/lua/self_test.lua`。
- 测试目标的注册函数只此两个(`realm_add_gtest` / `realm_add_lua_test`),不要绕开它们直接 `add_test`;脚本级集成的 `add_test` 收敛在 `tests/cmake/*.cmake` 里。

## MongoDB 夹具初始化（#119）

完整构建生成 `realmmesh_mongodb_fixture`：使用现有固定版本 C 驱动在独立进程中
初始化真实单成员 `rs0` 并等待 `hello` 同时确认副本集名称与可写 Primary。
使用 `MongodProcess` 的真实后端集成目标显式依赖它；DevServices 的 CTest 环境传入同一
可执行路径。一次完整 CTest 通过 `MongoCtestFixturePrepare` /
`MongoCtestFixtureCleanup` 共享一个本地副本集，依赖声明也让定向 CTest 自动准备与回收。
GTest 每例及 DevServices 每条用例使用独立数据库；后者的服务重启仍读同一用例数据库。所有数据回读继续经真实 `mongosh`，辅助程序不进入
产品二进制，也不争用被测进程唯一的 C++ 驱动实例。

`REALMMESH_TEST_MONGODB_INITIALIZER` 可覆盖测试初始化器；显式路径缺失或执行失败会
让夹具失败并回收 `mongod`，不会静默改用旧路径。无构建路径的独立夹具消费者保留
旧 `mongosh` 初始化。辅助程序的截止时间涵盖端口等待、驱动调用和 Primary 就绪；
`MongodProcess` 将原 30 秒预算的剩余时间传入，回收时恢复暂停的服务，发送 TERM 后
最多等待 2 秒再 KILL 并回收子进程。手动开发脚本仍使用原初始化流程。

Linux 上，长时间复用的测试 `mongod` 可能在创建和回收多批临时库时耗尽继承的 1,024 个文件描述符。
共享夹具只在启动该子进程时提高 `RLIMIT_NOFILE` 软上限，目标为 64,000，受已有硬上限约束。
已有更高额度时保持原值。CTest、守护进程、业务服务和系统配置保持原有限制。
若 `ctest-<owner>.mongod.log` 出现 `Too many open files`，先核对该进程的软硬上限。

共享夹具的守护进程绑定启动它的 CTest PID 与进程出生时间。CTest 正常结束时，
清理入口等待真实 `mongod` 退出并移除临时数据；CTest 被强制结束时，守护进程检测
所有者消失并完成同样的回收。准备失败不会发布就绪状态，CTest 阻止依赖用例运行。
多个 CTest 运行按所有者分别建目录，消费者借用前检查祖先关系，互不借用。
`ctest --repeat until-fail:N` 会重复准备入口；相同所有者的就绪状态与后端匹配时，
每次用真实初始化器重新验证 Primary 后复用。未就绪、失效或不匹配的状态不会被覆盖。
准备被中断时等待守护进程完成清理；初始化器与后端各自保留 2 秒 TERM/KILL
预算，守护进程拥有独立的 5 秒收尾预算。临时状态仅用于本地测试编排。

回收数据目录前，守护进程把 `mongod.log` 复制为
`<build>/mongodb-ctest-fixtures/ctest-<owner>.mongod.log`，只保留最近一次运行的一份，
偶发的写关注超时等失败事后仍能查服务端现场；全量重跑带 `--output-on-failure`。
`player_data_store_test`、`scene_store_test`、`login_verify_service_test` 与 Realm/Scene
旅程夹具在用例结束时经 `realmmesh_mongodb_fixture --drop-database` 删掉本例的
`realmmesh_test_*` 库，共享副本集的库与集合数量不随全量运行累积。

`point_player_data_at` 指向共享副本集时把 `socket_timeout_ms` 放到 7 秒、
`write_concern_timeout_ms` 放到 4.5 秒（生产两项均为 2 秒）。Realm 的角色数据总预算
仍为 6 秒，前 5 秒可用于排队与执行。隔离进程按启动时剩余工作时间收紧各阶段上限。
`retry_unavailable` 每次尝试的截止（`data_call_deadline()`，12 秒）晚于服务端预算。旅程用例
的长训练循环与 Scene 期望成功的 Enter/Move 经 `retry_unavailable` 以同一 seq 重放
3010；建角只在确实观察到 3010 后才按名字找回已落库的角色。独占 `mongod`（故障注入
夹具）保持生产超时。

`MongodProcess::shared()` 在 CTest 环境中借用已准备的副本集，在独立进程中仍自启；
公开默认构造继续拥有独立实例，初始化失败/超时契约因此仍验证真实启动与回收。
已指定的共享夹具未就绪或状态过期时失败，不静默启动另一个后端。DevServices 传递 CTest
所有者给其子测试进程，进程祖先校验拒绝借用无关 CTest 的后端。

`MongoCtestFixtureTest` 通过真实嵌套 CTest 和实际 MongoDB 验证准备与 Primary、
跨进程独立数据库隔离、准备失败的依赖阻断，以及 SIGKILL CTest 后的进程与数据回收。
契约还覆盖准备中断，以及重复三次消费者实际执行、同后端和最终完整回收。

`scene_store_test` 复用上述隔离夹具验证角色场景记录的归属条件写、序号重放、重绑/撤销与
训练写入隔离（#161）。其中确认失败注入用例独占另一个临时副本集，通过显式
`MongodProcess::TestCommands::Enabled` 启用服务端测试命令，注入一次 findAndModify 的
writeConcernError；验证旧值仍为 Unknown、majority 回读精确结果后才能确认及回放。
共享 CTest 后端与默认独占夹具都不启用测试命令，避免故障注入影响其他用例。
`realmmesh_test_mongodb` 同时传递源码根定义，确保所有消费者都能回退到 Linux 安装器的
`.tools` 路径；Linux 的 `SceneToolDiscoveryTest` 在工具不在 PATH、无显式覆盖时真实启动
副本集并运行 mongosh，防止只有 Homebrew 环境能通过的回归。
准备、清理和契约共三项串行 `integration` 测试，完整入口计时包含全部成本。

`MongoFixtureTest` 是串行 `integration` 契约，使用真实本地后端验证初始化、Primary、
初始化失败、超时回收与构造失败后的进程/目录清理。它也计入完整入口性能门槛。

## 原生编译缓存（#124）

配置变量 `REALMMESH_CCACHE=AUTO|ON|OFF` 控制所有原生 C/CXX 目标（含测试与 FetchContent 依赖），默认 AUTO；libsodium 外部 Make 不缓存。可用 `cmake --preset dev -DREALMMESH_CCACHE=OFF` 配置后运行相同 `./scripts/build.sh`，关闭不会删对象缓存。用户预设覆盖目录、工具与 5GiB 上限；CI 显式 ON／2GiB。配置和 launcher 选择不会改变用例标签、合集或测试并行。缓存的命中/失效/缺失/损坏与淘汰验收及未覆盖组合见[阶段报告](../docs/research/build-optimization-results.md)；本机缓存与 CI 恢复/保存的净成本不能混算。

`CompilerCacheConfigTest` 使用 Python 3 与真实 Ninja，覆盖配置、关闭和 CI 兼容键；不要求本机安装 ccache。有效 ccache ≥4.8 可用时另注册 `CompilerCacheNativeTest`，即使主构建 OFF 也运行同一套原生缓存对照；显式工具路径会传入夹具。无有效工具时配置日志明确说明未注册，不能称为缓存行为验收通过。Native 测试验证源码/头/宏/flags/编译器内容/生成头、损坏回退、淘汰后重编、错误传播与实际测量统计目录；使用隔离目录和真实可执行结果。

CI 的可选手动参数 `ccache_acceptance=true` 在同一 runner 上完成三组 OFF/远端热 ON 空完整产物配对；首次填充、OFF 与热 ON 分别跑同一完整串行 CTest，Linux 保留 QUIC 与 M1–M4。性能计时含检查/恢复/保存，正确性测试计时另列；原始证据、失败与维护快照清理流程见 [build-bench](../tools/build-bench/README.md)。普通 PR 不发布共享缓存。判定 CLI 的自测为 `CompilerCacheCISummaryTest`，单独运行 `python3 tests/scripts/ci_cache_summary_test.py`，不能代替 C++ 全集或真实 CI 配对。

Native 夹具按实际编译输入（两个源码、普通头与存在时的生成头）的最新 mtime/ctime
计算剩余安全等待，保持原有 1.05 秒余量；配置已经消耗的时间计入文件年龄，未改输入的
重新配置不重复完整等待。夹具不改文件时间、不放宽 sloppiness，每例仍独立配置目录与
缓存；冷/热及生成头重建另外断言两个编译请求的 direct hit。[#119 后续评估](../docs/research/build-fixture-waits-119.md)
记录局部收益与完整入口门槛的区别。

## 本地登录分片

按[分片工具说明](../tools/loadgen/README.md)运行 `LoadgenConfigTest` 和
`LoadgenIntegrationTest` 中的保持与 CLI 用例。单登录槽依次驱动两个连续账号，
用比保持窗口更短的 Realm 空闲超时验证首个会话能跨越下一次登录。另一个用例故意使
空闲超时短于心跳间隔，要求保留入场记录并将该会话记为非预期断开。CLI 用例在
三个机器人上检查分片 JSON、分档轮询、环境变量凭据以及失败、跳过和脱敏行为。
`M5PlanTest.FreezeAndReconcile` 检查离线计划和报告对账，复现命令见[本地准备](../docs/operations/m5-preparation.md)。
这些回环用例不运行云端 M5，不能给出百万连接的容量结论。

### Queue Scheduler 多副本验收

`QueueStoreEtcdIntegrationTest.MeasuresBatchedIssuance*` 在进程内调用真实本地 etcd，分别从空快照和带 150 批放行历史的快照提交 1700 个新号。对照每千个新号的进程 CPU 时间时保持相同编译配置，核对 54 笔事务、冷启快照和身份映射。该计数排除独立的 etcd 进程和外部客户端。完整容量验收另走 HTTPS，带上签名、网络和复制开销。

`QueueReplicaAcceptanceTest.QuorumAndCapacity` 在全量 CTest 中检查投票成员、同版本哈希、少数派拒绝、运行失败回收和判定规则。真实三成员冒烟单独运行 `python3 scripts/run-queue-replica-acceptance.py --preset dev --profile smoke`。容量矩阵使用 `--profile capacity`，每组每轮 160 个客户端各取 768 个号，每号使用独立 TLS 连接。25 Hz 三成员每轮均须达到每秒 1700 个确认，同时通过所有对照与故障验证。详见[多副本验收说明](../docs/operations/queue-replica-acceptance.md)。

另用 `--profile follower` 验证发号过程中暂停一个跟随节点、两票继续写入、原成员在发号结束前追平。脚本记录水位及恢复耗时，这组故障对照不计入容量判定。

对已有输出使用 `python3 -B scripts/run-queue-replica-acceptance.py --reconcile <组目录>`。离线用例同时修改单轮结果和汇总，检查时间窗口、CPU 开销、副本校验、少数派拒发和恢复步骤相互矛盾时能否拒收。

`QueueReplicaAcceptanceTest.EtcdMutualTls` 以真实 etcd 检查 CA、服务器地址、客户端证书、私钥和连接复用。指定 `--tls` 可在回环启用双向 TLS。指定 `--voters` 则需要独立 Linux 压测机和三个独立 Linux 投票节点，客户端 API 与 Raft 连接强制双向 TLS。见[跨虚拟机准备](../docs/operations/queue-replica-acceptance.md#跨虚拟机运行)。

### 实际入场与会话保持

`RealmSessionHoldTest.*` 用受控会话验证迟到回包、慢探测、常规心跳跨过保持窗口、工作线程启动失败以及最终探测抛错后的回收。正常登录和保持用例还须核对真实会话及心跳计数。

`LoginChainTest.GrantExpiry*` 和 `LoginChainTest.LoginDeadline*` 检查拨号和退避后是否还允许 Attach 或重新验证。Grant 剩余 1 秒时，10 秒的本地退避会在 Grant 到期时结束，服务端建议的 2 秒仍需等完。两种情形都不能超过登录总时限。等待写入时过期的身份由 `QueueServiceTest.ExpiresWaitingRequestsBeforeTheyReachStorage` 检查状态码、重试提示和实际入库批次。

`EtcdAdmissionCommitTest.*` 对照原预留、换租约、旧编码、多次提交和存储回复不明确的路径。执行 `python3 -B tests/scripts/login_entry_acceptance_test.py build/dev-ninja -k gateway_commits` 可单跑四服务回环。第一名玩家核对消费键读取、预留与提交三次访问，另有一次租约授予。第二名玩家由夹具在 etcd 重复同一笔提交，以真实冲突响应替代首次成功回复，检查修改版本未变且仍完成入场。探活不计入消费键访问。

`QueueServiceTest.ConcurrentScrapesKeepIssueAndReleaseMetricsConsistent` 一边通过 HTTPS 发号，一边读取指标。每次抓取都要满足已发号数减去放行水位等于队列长度。每批只放一人时，放行批次数也应等于放行水位。即使最终数据完整，`LoginEntryAcceptanceTest` 的时间线中途出现单行矛盾也会拒收。

`EtcdServiceRegistryTest.Renewal*` 分别暂停租约授予和续约事务，检查最新值与实例一起迁移，同一注册后续写入绑定新租约，其他注册仍能更新。`EtcdServiceRegistryTest.DelayedRenewals*` 覆盖多笔结果未知的补登记。执行 `python3 -B tests/scripts/login_entry_acceptance_test.py build/dev-ninja -k lost_renewal` 可在真实 etcd 提交后丢弃续约回执，检查客户端只读核对租约、保留有效额度并撤销旧租约。入场夹具还会核对两份额度与实例注册的租约，并从 Gateway 与 Realm 日志复核发布失败次数。

`LoginEntryAcceptanceTest.*` 核对账号分片、实际放行额度、消费记录、服务快照、连续全员在线时长与客户端终态。四服务回环每次单独启动并回收一份隔离的 `mongod`，与完整 CTest 共享实例分开。另一个回环用例在 etcd 确认写入后断开双向 TLS 连接，要求 Queue 仅回读映射和快照，客户端取号一次即可进入 Realm。对缺失、混用、摘要不符和时间线与原始快照矛盾的证据均应拒收。

运行 `python3 -B scripts/run-login-entry-acceptance.py --profile pressure --tls` 做三轮 250 个独立账号、64 个登录槽的压力对照。用 `--reconcile <本轮目录>` 离线复核。可用 `--shard-start-interval-ms` 指定相邻分片计划启动时间差。回环测试刻意把间隔拉长至 1.2 秒，检查等候期间持续采样，篡改启动顺序、启动偏移和 Gateway 超预算计数都会导致复核失败。详见[实际入场压测](../docs/operations/login-entry-acceptance.md)。

## 四进程登录放行

构建后运行 `ctest --preset dev -j1 -V -R 'DevServicesScriptTest.FourProcessRelease'`。
每例用独立的 etcd 和隔离的 MongoDB 副本集数据库，10 个账号通过 TLS/TCP 登录。
先启动 Login Verifier、Queue 和 Realm，确认全部取号并在一个完整的两秒放行周期内保持
零放行。随后启动 Gateway，分别把 Queue 的单批上限、Gateway 拉取额度和 Realm
连接上限在临时配置中设为 3、4 和 5，其他两项保持开发默认值。

逐批采样 Queue 的 `/metrics`，检查首批人数、已放行水位单调递增、单批上限、
最终空队列和总批数。要求十个账号均完成 Handoff、进入 Realm 并通过心跳。
报告里的 `elapsed_s` 从启动 Gateway 后开始观测时计时。这里只验证四进程放行行为，
生产容量还需要单独测量。

## Scene S1–S5 验收

`./scripts/run-scene-acceptance.sh --preset NAME --jobs N` 先构建再执行单分片状态机、
mTLS、Realm 工作线程/双实例隔离边界和真实多进程旅程。新增 `scene_shard_test` 为 unit；
`tls_mutual_auth_test`、`realm_scenes_test`、`scene_journey_test` 为 integration。
Scene 与 Realm 测试身份经独立 CA 生成于构建目录，缺证书、错误 CA/身份/ALPN 都有真实
握手拒绝测试。旅程使用隔离 MongoDB，核对双人二十次移动后的快照/事件/数据库；详细
报告与服务日志保存在构建目录的 `acceptance/scene-reference-loop/`。参见
[运行说明](../docs/operations/scene-reference-loop.md)。

S3 的 SceneTransferTest 注入准备/CAS/激活/移除响应丢失，验证旧移动结算、幂等回放及实例
隔离；SceneTransferJourneyTest 使用真实 Realm、MongoDB、etcd 和 Scene A/B。SIGKILL 重启
前等待旧注册实际消失；Realm 切换点崩溃用生产 SceneShard 的 mTLS IO 替身暂停激活，证明
目标已提交而未激活时不会回滚。GTest 原始 XML 保存在专项报告 gtest/，包含数据库核对属性。

转场快照测试分别覆盖三层行为。协议测试核对角色、分片、绑定版本、坐标与事件水位。
TLS 客户端测试统计目标状态查询次数，检查旧分片通知的清理和目标分片新事件的保留。
双实例旅程核对目标快照的两名成员，并验证下一次移动从该水位继续。

RealmScenesTest 还覆盖数据库撤销持续失败、移除持续返回 BUSY 时的有界停机，及停机必须
等待已发出的持久写结算。回归失败时夹具解除注入故障并回收线程，不让失败测试永久挂起。


S4 的 SceneShardStoreTest 使用真实 MongoDB 事务覆盖承载并发 CAS、实例排空与首次分配
竞态、旧承载写拒绝及稳定 shard_id 恢复。SceneDynamicJourneyTest 与
SceneDynamicJoinJourneyTest 使用隔离 MongoDB、真实 etcd、生产 Realm/Scene A/B 与控制 CLI，
核对动态加入、排空完成/满目标明确失败、幂等尝试和同片重建；同时查询真实 /metrics 核对进度、
失败及承载计数。目标容量测试保留 16 个实际登录选角的角色，两平台同规模；四路私有
WireLoginTransport/EnterRealmRedeemer 只并发准备登录，后续选角、进入、转场与全部断言仍逐个
执行，避免无关的串行等待占满 macOS CI 测试预算。每个客户端独占其 Realm Session，结束时回收。

Scene 控制子进程也有 RAII 退出/回收，日志随该旅程归档。统一入口增加上述三组必选项，漏组或
跳过均不能形成通过报告；它依然只证明本机多进程 TLS/TCP，Linux 既有 QUIC 门禁单独保留。


S5 的 SceneFaultJourneyTest 使用独占的真实 MongoDB 副本集与生产服务，组合 MongoDB 暂停恢复
后的重试/承载丢失、排空目标故障/同名重启/新尝试，以及慢消费者溢出/重新登录/其他分片
隔离。SceneOutboundJourneyTest 在握手前设置小 TCP 接收窗口，停止读取后以生产心跳回包
压满 Realm 的 4KiB TLS 出站缓冲；断言结构化拒绝日志与慢端仍打开时的绑定撤销，随后
重新登录核对落点和旧绑定隔离。通知边界保留 257 次真实提交（两平台相同），因宿主固定 20Hz 调度，旅程目标截止
为 360 秒；不改变生产循环或稀释边界。私有后端故障不影响共享副本集。夹具结束有界回收
服务并核对监听端口，私有 MongoDB 另核对回收；共享后端由 CTest 清理入口收尾。

统一脚本对照构建后的 CTest 发现清单和显式故障矩阵，要求数据库/回收属性与实际 HTTP
指标齐备，源码运行前后相同；失败、跳过或缺证据均非零。SceneAcceptanceReportTest 的
十项合成输入契约验证拒绝边界，不替代业务外部后端证据。阶段交付要求双平台当前源码
全量与各三次统一验收，所有原始日志、逐例与配置哈希独立保存，失败目录不得覆盖。

## 玩家数据事务故障（#186）

`PlayerDataTransactionTest` 与 `PlayerDataRetryFailureTest` 使用独占且启用测试命令的真实副本集，
覆盖持续提交写关注失败、提交断网、事务体持续冲突，以及瞬态冲突后预算内成功。
另用带主键冲突信息的 `DuplicateKey` 验证连续换编号不能重置事务预算。
等到同一事务的提交确认连续丢失后再注入瞬态错误，核对仍然抛出 `PlayerDataError`，新角色可按名字找回。
故障持续时必须在测试上界内抛 `PlayerDataError`；先解除故障再断言，保证旧实现失败时也可回收。
确认丢失后核对已提交角色并按原名字重试，防止误把未知结果当作回滚。
`RealmTransactionFailureTest` 走真实登录链与 Realm RPC，验证提交确认失败返回 `3010`、
同一会话可查询已提交角色并继续选角。独占测试库沿用生产连接超时，故障点不作用于共享 CTest 副本集。
共享测试库的写关注和套接字超时分别放宽到 4.5 秒和 7 秒，客户端单次尝试预留 12 秒。
Realm 角色数据工作进程还受绝对工作截止约束，阶段超时随剩余时间收紧。

`PlayerDataPoolTest` 将池限制为一个客户端，通过 `waitForFailPoint` 确认真实读取已占用它，
验证第二个读取在池等待上限内失败、连接归还后正常恢复。仅独占副本集启用有限时长故障点，
旧实现失败也会收尾，不使用固定睡眠猜测客户端已占用连接。

定向入口：`ctest --preset dev -R 'PlayerDataPoolTest|PlayerDataTransactionTest|PlayerDataRetryFailureTest|Realm(TransactionFailure|DefaultDeadline)Test' --output-on-failure`。
事务预算在操作之间检查；同步驱动调用和 abort 清理不能被预算中途取消，详见架构文档。

## Chat C4 双承载验收

`DualSceneDualChatJourneyTest`注册在已有`scene_journey_test`目标中，沿用其`integration`、
`RUN_SERIAL`与360秒截止。夹具拉起生产登录入口组、一个Realm、动态Scene A/B、Chat A/B、
真实etcd及隔离MongoDB；测试CA另生成`chat-dev-02.chat.service`精确身份。Chat A静态承载
Realm Channel和分片1，Chat B静态承载分片2，不允许发现失败后改投。

三条旅程覆盖显式转场/单Chat故障/同名重启、同分片换承载重建、Scene排空迁移；逐例核对
Scene Channel隔离、跨Scene Realm Channel顺序与连续资格、旧资格过滤、新Epoch/W、训练/心跳
共存，以及MongoDB场景序号、Confirmed Location、旧写隔离。夹具结束核对入口、Realm、
Scene A/B、Chat A/B、etcd与监听回收，共享MongoDB由CTest fixture清理。定向运行：

```sh
ctest --preset dev -j 1 -R '^(MongoCtestFixturePrepare|DualSceneDualChatJourneyTest\.|MongoCtestFixtureCleanup)'
```

## Chat C5 组合故障与阶段总验收

`./scripts/run-chat-acceptance.sh --preset NAME --jobs N`沿用preset实际`binaryDir`和公共构建预算，
构建并串行执行C1–C4全部Chat相关目标及C5新增矩阵。必需分组包括`ChatProtocolTest`、
`ChatChannelsTest`、`ChatServiceTest`、`RealmChatTest`、`ChatSessionTest`、`ChatJourneyTest`与
`DualSceneDualChatJourneyTest`；它们分别守住线格式、排序/资格、生产mTLS、Realm异步接线、
参考客户端、真实入口组和双承载Scene回归。

C5新增两条不能互相替代的饱和证据：`ChatServiceTest`在默认1MiB出站上限下让真实mTLS慢端
停止读取，并从结构化日志确认已有积压后的`outbound_queue_rejected`；`ChatSessionTest`在真实
TLS参考客户端边界注入第257条通知，确认256条/256KiB缓存溢出只关闭该Realm Session。另有
Realm SIGKILL/同名重启旅程核对新活动链路、旧资格清理及既有Scene/训练事实。
Scene、Realm、Chat 与 Friend 的同名重启都要先确认旧注册键已消失。用
`./scripts/test-fast.sh --target service_registry_test --test-regex RegistrationWaitTest`
检查查询失败后恢复、损坏值仍占用注册键、同服务其他实例仍在线以及超时诊断。
用 `EtcdServiceRegistryTest` 复查响应损坏时保留快照及续约与注销交错时的快照读取。重启等待超时时，日志区分最后一次
查询失败与目标仍在注册表中两种情况。

Realm、Scene 和 Chat 多进程旅程会先绑定待用的回环 TCP 端口，启动对应进程前才归还。
预留的套接字不监听，其他进程执行新程序时也不会继承它们。用
`ctest --preset dev -j1 -R '^JourneyPortReservationTest' --output-on-failure`
检查入口组和 Realm 启动前无法抢占端口、启动后能登录并完成心跳。出现分片就绪超时时，
先在本轮 `ctest.log` 检查 Realm 的启动结果和端口绑定错误。

每轮写入 `<binaryDir>/acceptance/chat-reference-loop/<UTC>-<pid>/`，保留配置、构建与 CTest 日志。
报告对照运行前后的 Git 版本、工作区文件内容（含未忽略的未跟踪文件）、Lua、`main.config`
和 CMake 预设的 SHA256。发现清单和 JUnit 须逐例一致，七个 C++ 分组的每例都要有唯一通过的
原始 GTest 记录。报告器和 MongoDB 准备、清理只核对 CTest 结果。

按用例展开 `services/` 即可核对各服务实例的结构化日志。登录选角、Chat/Realm 重启旅程各保留
Chat 和 Realm 两份 HTTP 样本。排序回放与真实慢端用例各保留一份 Chat 样本，双承载故障用例
按实例区分两个动态端口的样本。每份样本独立核对拒绝计数（含零值）及 Accepted、Rejected、
Unknown 三种结果。Chat 每种非零结果必须有对应的 `chat_send_duration_seconds` 直方图，
次数与该结果计数相同。Realm 的 `realm_chat_operation_seconds` 验证已入队的 `send` 操作，
本地入队前的拒绝只增加结果计数。两者都核对全部默认桶、累计顺序、`+Inf`、总次数和耗时总和，
缺项、重复或无效均判失败。`report.md` 和 `metadata.json` 列出各份样本的次数与总耗时。
其他旅程仍需数据库和回收属性。运行
`ctest --preset dev -R '^ChatAcceptanceReportTest\.FailClosed$' --output-on-failure`
可单独检查报告器的判定及失败归档。

证据缺失、重复、测试跳过或失败、运行中源码或配置变化均返回非零。每轮目录旁保留
`.tar.gz` 与 `.tar.gz.sha256`，包括失败轮次。复制两者后在同目录运行
`shasum -a 256 -c <运行编号>.tar.gz.sha256` 即可复核。macOS/Linux CI将报告、归档及校验文件上传为
`chat-c1-c5-<OS>-<run>-<attempt>` artifact，且缺文件即失败；configure失败会写入已登记binaryDir，
没有登记时写`.local/acceptance/chat-reference-loop/`，失败证据同样上传。阶段门禁要求两平台各
保留三次独立完整运行，不能用报告器合成测试或单次本机通过替代。

## Queue 持久发号

运行 `ctest --preset dev -j1 -V -R '^(QueueStore(EtcdIntegration)?Test|QueueServiceTest|QueueProcessRestartTest|QueueHandlerTest|QueueTicketingTest|HttpServerTest|WireLoginTransportIntegrationTest)[.]'`。故障用例核对同批重复身份、混合新旧身份、丢失提交回复、部分批次确认、等待超时、放行水位和强制终止后的原号找回。真实 etcd 使用隔离的数据目录与端口。

客户端用例验证收到 `503/2002` 和有效的 `Retry-After` 时沿用原身份重试，退避不能超过登录总窗口。暂停存储后第 257 个请求被拒绝的补充实验见[故障验证](../docs/research/queue-issuance-2026-12-26.md#故障验证)。

只做性能对照时运行 `ctest --preset dev -j1 -V -R 'Measures(Batched)?IssuanceWriteLoadAgainstTarget|Confirms(PipelinedBurst|FreshTlsPerTicket)AtDefaultTickRate' --repeat until-fail:3`，避免同时运行其他重负载任务。两项存储测试各发 1700 个新号码。独立进程测试分别使用流水线和每号一条新 TLS 连接，计入建连、HTTP 收发和签名。四项均纳入 Linux M2 报告。连接耗时包含这条连接上所有请求，只有每号新建连接的一组可直接读作单号延迟。[实测与限制](../docs/research/queue-issuance-2026-12-26.md)

## 好友服务

运行 `ctest --preset dev -j1 -R '^(RealmSessionsTest[.]Friend|Friend(Journey|FaultJourney|Protocol)Test|ConfigsLoadSmokeTest[.]Friend)' --output-on-failure`。追加 `--repeat until-fail:3` 可连续验证三轮。

玩家端运行 `ctest --preset dev -j1 -R '^(FriendCommandTest|SceneSessionTest[.]Friend|RealmSessionsTest[.]Friend|ConfigsLoadSmokeTest[.]RealmFriends|FriendSceneJourneyTest|BrowserFriendTest|BrowserSceneJourneyTest)' --output-on-failure`。协议和客户端用例覆盖伪造操作者、关联号、256 项完整名单、交错通知和断线后原编号确认。`FriendSceneJourneyTest` 走真实登录、选角与好友服务，验证跨 Realm 离线目标、重启恢复、原编号重放、暂停握手时的并发拒绝、心跳、移动和顶替。

运行 `ctest --preset dev -j1 -R 'PresenceBatch|OnlyFriendsSee|RequestStamps|FriendSceneJourneyTest' --output-on-failure` 验证在线状态和好友通知。双实例用例覆盖批内授权、跨 Realm 可见范围、会话撤销与晚到续期、到期未清理的租约、申请等量换人和过期。双玩家旅程验证离线申请、未订阅的在线角色、重复订阅、幂等重放、被顶替后重新选角、拉黑后不再提示和重启恢复。

`PresenceBatchIsolatesDamagedListsWithoutLosingLeases` 在同一批内覆盖多会话、损坏名单、正常名单和未建档的空名单。`DamagedInboxKeepsRenewingAndRecoversWithoutFalseNotices` 通过真实角色会话验证续期、暂缓通知与恢复后的完整提示。浏览器用例用虚拟时钟验证 500 毫秒后只补读一次、切换或关闭时取消、新通知取代旧计划，以及修改操作不自动重放。

浏览器旅程需要在配置前运行 `npm ci --prefix tools/browser-demo`。WebSocket 用例检查离线申请、拒绝重申、同意、删除与重放、交叉申请、拉黑隐私、订阅限定和空闲会话顶替。设置 `REALMMESH_DEMO_PLAYWRIGHT` 和 `REALMMESH_DEMO_CHROME` 后另验双窗口自动更新申请数、状态变化、未确认修改的恢复与满名单交互，详见[浏览器演示](../docs/operations/browser-demo.md)。

`RealmSessionsTest` 的好友用例覆盖未选角、顶替、关闭和预填操作者身份。`FriendJourneyTest.RealmSessionBindsOnlyItsSelectedCharacterUntilDisplaced` 在隔离库中选角，由工作线程通过真实好友 RPC 向另一 Realm 申请。用例核对截止、原编号重试和冲突，顶替后再执行旧会话准备的拉黑任务，要求零次拨号，另一实例仍能查到原申请。

`FriendJourneyTest` 启动真实 etcd 和独立好友进程。调用端以 Realm 证书访问各自具有服务端证书的好友实例，实例共享隔离 MongoDB 副本集。用例覆盖跨实例写读、同号并发重放、名额竞争、过期释放、资料缺失与恢复、身份拒绝、注销、进程崩溃、租约过期和重启。另以同向不同编号并发申请验证去重，用不同有效期的两台实例验证重复申请不延长记录，通过错误证书、错误 ALPN、过期截止和坏帧验证拒收行为及指标。配置用例校验单帧容量、每轮额度和时间范围。最大名单与缩容用例使用 32772 字节的最小合法出站缓冲。丢回复用例让本地 mTLS 代理原样转发请求，在收到实例 A 的申请、同意或屏蔽结果后断开下游连接，核对丢失的结果并向实例 B 确认原编号。独立的 `UnknownCommitCanBeResolvedOnAnotherInstance` 用例则在隔离副本集丢失提交确认。四实例用例保留三个失效注册，验证每次最多尝试三个地址。

运行 `ctest --preset dev -j1 -R 'SimultaneousCrossRealmApplications|ReapplicationCanCrossAFullInbox|ConcurrentRecipientsShare|ConcurrentAcceptsCannot|FriendListOrdersCurrentProfiles|ConsentCannotUseARequestExpiredBeforeSnapshot' --output-on-failure` 复查好友关系。两个调用端各持一张 Realm 证书，分别连接两台实例，同时发起相反方向的申请，核对双方名单、删除和旧编号重试。另由两个接收方竞争同一申请者的最后一个好友名额，检查未成功的申请仍在队列里。名单用例在隔离库中设置相同的建立时间和异常名字，验证稳定次序与资料恢复。过期用例用独占副本集延迟首次读取，在调用前后核实已跨过申请的到期时间。

运行 `ctest --preset dev -j1 -R 'FriendJourneyTest[.].*(Blocklist|ConcurrentBlock)|ConfigsLoadSmokeTest[.]Friend' --output-on-failure` 验证好友黑名单。双实例用例覆盖跨 Realm 拉黑、互相拉黑、私有查询、解除后原编号重试和丢回复后的 `BLOCKED` 确认。默认容量用例通过 RPC 拉黑 200 个离线角色，再分别尝试拉黑好友、申请者和申请接收者，核对满额不改变任何已有关系。并发用例验证两个实例竞争最后一个名额，以及拉黑与申请、交叉申请、同意和删除冲突后的两侧名单。隔离库中的并列时间、改名及损坏字段用于验证稳定排序和故障恢复。

运行 `ctest --preset dev -j1 -R 'MaximumCompleteLists|LowerCapacity|FriendProtocolTest|ConfigsLoadSmokeTest[.]Friend'` 验证三类容量。两个好友实例都使用临时配置，复用隔离副本集和真实 etcd。最大名单用例在两个平台都保留 256 项，宿主以 `--tick-rate 100` 运行，好友旅程每例截止 120 秒。257 个离线角色的名字各由 16 个四字节码点组成，互不相同。它们使用最大 Realm 编号和靠近 `UINT64_MAX` 的角色编号。调用端逐个发起申请、同意、拉黑，检查三份完整名单、顺序和第 257 项的拒绝。协议测试另用最大关联号和时间值核对实际编码大小。缩容用例同时填满三类名单，停止两个实例后把上限从 2 调至 1 再重启，逐项核对原名单、满额拒绝、释放名额和恢复写入。

`DefaultQueueRetainsOneHundredOfflineApplicants` 让 101 名离线角色通过调用端向同一角色申请。写入实例用默认容量接收前 100 条并拒绝第 101 条，另一台配置较小容量的实例仍能完整读回前 100 条。名额竞争用例在旧申请过期后重放成功和满额两种结果，再以新编号申请。资料故障用例检查缺失、空名字和含空字符的名字，恢复后再次查询须返回完整队列。

运行 `ctest --preset dev -R StalledHandshakeLeavesTimeForAnotherInstance --output-on-failure` 可单独复查握手超时。用例暂停已注册的好友进程 A，保留 TCP 监听。只允许 A 时，握手超时且修改尚未发出。允许 A 和 B 时，同一请求能在总截止时间内经 B 完成，恢复 A 后能读回申请。

`BackgroundWatchKeepsLastSnapshotAndFindsReplacement` 使用真实的后台订阅。etcd 暂停后，调用方仍能利用上一份完整快照访问已授权的实例。etcd 恢复后，后台订阅会自动观察旧实例注销和同名新实例加入。

`DelayedRenewalCannotReplaceOrRemoveTheNewFriendInstance` 通过真实 etcd 手动控制旧地址的续约时机。先验证正常续约和租约过期后无人接管时的恢复，再等该租约过期并启动同名新进程。重复登记和迟到的续约都不能覆盖新地址。旧注册注销后，调用端仍能在新实例确认原申请，另一实例只读到一条记录。

运行 `./scripts/test-fast.sh --target service_registry_test --test-regex 'RemovalCannotOvertakeInitialSnapshot|OlderRefreshCannotRestoreARemovedInstance'` 可复查订阅顺序。两个用例分别在初始快照交付期间和一次查询返回之前触发另一轮刷新，要求同一个实例只加入、移除各一次，且加入在前。

`FriendFaultJourneyTest` 单独拉起启用测试命令的本地副本集，用 MongoDB `failCommand` 制造提交确认丢失和读取阻塞，核验未知结果、实例繁忙、客户端满额、共享截止时间、停止和资源回收。`FriendProtocolTest` 单独验证完整列表的帧上限与 Envelope 校验。

## 角色数据进程隔离（#186）

`RealmTransactionFailureTest` 在独占副本集上阻塞真实读写或事务 abort。客户端必须在
500 毫秒总预算加 250 毫秒调度余量内收到 `3010`，同时检查 Realm 没有存活或僵尸工作进程。
`RealmShortReadTest` 单独把测试总预算设为 1300 毫秒，保留 100 毫秒回收时间。每次读取阻塞 675 毫秒，
要求至少命中两次，在预算加 250 毫秒调度余量内收到 `3010`。核对上次所选角色未改变，解除故障后可重选。
`PlayerDataTransactionTest.CharacterIdCollisionsShareTheOriginalBudget` 在 425 毫秒的事务预算中每次插入阻塞 125 毫秒后报告编号冲突。
要求命中 2 到 4 次，750 毫秒内停止，未创建角色且故障解除后可再次建角。
两例分别记录 `cumulative_reads` 和 `collision_attempts`。
另用 `RealmDefaultDeadlineTest` 保留生产默认预算与 12 秒客户端截止，持续丢失提交确认时要求
6 秒内收到 `3010`，并能按原名字找回已提交角色。选角与训练的确认丢失后分别重试，
以原训练序号确认经验与徽记只增加一次。
`InFlightOperationHonorsRequestDeadline` 在解除故障前检查进程，按第一笔请求的编号从 Realm 日志读取
`deadline_released_us` 与 `deadline_outbox_us` 对应的回收和出站耗时。
`deadline_elapsed_us` 单独记录从客户端发起到收到回复的总耗时。用例缩短测试副本集内孤立事务的寿命来验证恢复，生产 MongoDB 参数保持原值。
`RealmColdConnectionTest` 使用本例创建的数据库用户，覆盖冷连接、无法选主和 SCRAM 认证阻塞。

`RealmWorkerSaturationTest` 使用两个真实会话、两个工作线程和每进程一个客户端的池上限。
两轮同时耗尽工作时间并回收全部工作进程，第三轮再次同时进入真实读取并成功。
分别记录进程回收与客户端观测时间。`RealmSessionsTest` 在出站接口记录排队过期的结算时间，
并验证新请求复用容量、旧写撤回后顶替会话继续选角，以及旧回包不能影响新会话。
`InGameCreateKeepsPhaseErrorDuringPendingTraining` 核对训练阻塞时再次建角立即收到 `3003`。
`PipelinedRequestsRunInArrivalOrder` 核对尚未完成选角时，紧随的训练会等待选角完成。
`RealmWorkerTest` 直接启动工作进程，验证 TLS 握手无响应、IPC 错误帧、工作截止和父端断开。
该组逐个操作验证参数不完整时在连接数据库前拒绝请求，Linux 和 macOS 使用各自的进程后端。
真实建角回复须区分成功、名字占用和角色数达到上限。
见[验收矩阵](../docs/specs/player-data-request-deadline.md#验收矩阵)。

```sh
cmake --build --preset dev --target realm_journey_test realm_worker_test realm_sessions_test player_data_store_test configs_load_smoke_test bounded_work_pool_test
ctest --preset dev -j 1 -R 'Realm(Worker|WorkerSaturation|ColdConnection|ShortRead|TransactionFailure|DefaultDeadline|Sessions)Test|PlayerData(Pool|Transaction|RetryFailure)Test|BoundedWorkPoolTest|RealmDataDeadline' --output-on-failure
```

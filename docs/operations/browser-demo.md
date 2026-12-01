# 本机双人网页演示

开发账号来自 `configs/common/accounts.lua` 的首次导入，已有数据库以库内账号与口令为准。角色、经验与最后确认的场景位置随数据库保留。

准备 CMake 开发环境、Python 3、OpenSSL（支持 `req -addext`）、Node.js 22 或更新版本及 npm。
在仓库根目录执行：

```bash
./scripts/install-etcd.sh
npm ci --prefix tools/browser-demo
cmake --preset dev
cmake --build --preset dev --target realm_mesh realm_browser_client
```

使用共享开发库时，先按[共享开发 MongoDB](shared-mongodb.md)配置连接，再运行
`./scripts/run-browser-demo.py --preset dev`。使用本地副本集时，先启动
`./scripts/run-mongodb-dev.sh`（已运行即可复用），在另一个终端运行：

```bash
REALMMESH_DEMO_PORT=3000 ./scripts/run-browser-demo.py --local-mongodb
```

本地模式使用 `127.0.0.1:27017` 的 `rs0` 和独立数据库 `realmmesh_browser_demo`。
启动器创建临时服务配置、接入证书与 Realm/Scene 的 mTLS 身份，启动专用 etcd、
登录验证、排队、Gateway、Realm 和两个 Scene 分片。游戏进程使用回环地址与
自动分配的内部端口。浏览器客户端桥接进程信任本次生成的接入证书。按 Ctrl-C
停止演示进程，数据库可继续运行。

## 试玩

在启动演示的机器上访问终端显示的网址。默认端口为 8787，上述本地 MongoDB 示例使用 3000。可注册专用开发账号，也可使用首次导入的 `player` 或 `pinned`，口令见 `configs/common/accounts.lua`。用两个不同账号分别登录，可观察对方在同一场景中的移动。

1. 登录后选择已有角色或创建新角色。进入松风营地后，侧栏显示角色的等级与累计经验。
2. 用 WASD、方向键、点地或触屏摇杆移动。走到向导阿岚附近交谈，再到林教官处训练。距离检查使用 Scene 已确认的位置。默认规则每次训练增加 10 经验，每满 100 经验升一级，上限为 10 级。
3. 打开「排行榜」查看本 Realm 经验最高的 20 个角色。每个角色独立计分，同分并列，名字决定同分条目的显示顺序。
4. 在「地图」中选择星落遗迹，或走到渡船人附近乘船。切换成功后可看到目标场景的玩家和人物。遗迹里的石卫可以对练，摆渡人可以送你返回营地。
5. 重新登录或切换角色，再查看角色的经验、分片和位置。重新启动演示时使用同一个数据库即可继续。

## 双客户端移动同步

同一网页桥接进程上的玩家移动后，桥接进程提示同场可见的浏览器刷新。观察方用自己的 Scene 会话读取坐标。如果第一次读取时远端成员还没有变化，客户端会在 120 毫秒后补读一次。闲置且页面可见时，每秒进行一次状态校准。

在同一台云电脑上用两个 Chromium 窗口测试，两次各测 40 步，交替向左、右移动。从发送移动命令到另一个窗口收到确认坐标，旧版的中位数 / P95 为 336 / 494 毫秒，调整后在全量测试结束时复测为 193 / 349 毫秒。观察方静止 6 秒期间的状态请求从 19 次降至 6 次。移动方自身收到确认的中位数约为 188 毫秒，两版相近，其 P95 在这组样本中从 241 毫秒升到 347 毫秒。样本记录 WebSocket 消息到达时间，不含最后一帧的画面绘制。

## 调整场景与 NPC

[场景目录](../../tools/browser-demo/adventure.json)包含两个 Scene 分片的显示名、介绍和 NPC 配置。修改 NPC 的坐标、名字、职业、按钮文字或对白后，重新连接网页即可加载。新增 NPC 使用唯一的 `id`，`sceneId` 对应承载它的分片，`x`、`y` 使用 Scene 网格坐标。动作 `talk` 显示对白，`train` 请求 Realm 训练，`travel` 还需指定另一分片的 `target`。本启动器提供编号 1 和 2 的分片。

网页只连接本机兼容进程。演示使用临时自签接入证书；Scene 内部连接仍校验独立 CA
和服务身份。不要把本机试玩端口反向代理至公网。客户端接口与验收范围见
[首版规格](../specs/2026-11-18-browser-mmo-demo.md)。

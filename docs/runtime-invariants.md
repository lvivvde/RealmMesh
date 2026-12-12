# 框架与共享领域层的并发、所有权和协议不变量

[架构图](architecture.md#线程边界)说明消息经过哪些线程。下文按调用入口列出修改时要保留的行为，
每节附有可按名称筛选的[测试](../tests/README.md#运行方式)。术语见[领域词表](../GLOSSARY.md)。

## 服务注册与发现

[`ServicePublisher`](../framework/cluster/src/service_publisher.cpp) 和
[`ServiceResolver`](../framework/cluster/src/service_resolver.cpp) 都借用 Service Registry。
先销毁这两个对象，再销毁注册表。前者析构时尝试注销 Service Instance，后者取消 Watch。

### 注册与续约

- Service Publisher 由宿主串行调用 `tick()`。注册失败后，`tick()` 在重试时间到来前直接返回 `false`。
  `registered()` 只表示本地持有注册编号，不能据此断定远端 Lease 仍有效。
- [`EtcdServiceRegistry`](../framework/cluster/src/etcd_service_registry.cpp) 首次注册用事务要求实例键不存在。
  同一个后台维护线程先处理需要续约的注册，再执行 Watch 差分。关闭 `background_maintenance` 后，
  `poll_once()` 只推进 Watch，调用者还要定期调用 `refresh_registration()`。
- 续约先申请新 Lease。更新实例键的事务要求该键仍绑定本地记录中的旧 Lease。
  比较失败时只能按首次注册的条件申请空位。同名实例已接管时，迟到的续约不能改写它的地址，
  旧进程注销时也只撤销自己持有的 Lease。
- 实例键更新成功后，逐个改写 `put_leased()` 已成功登记的附属键，再切换本地记录并尝试撤销旧 Lease。
  这些写入各自提交。中途失败时会尝试撤销新 Lease，已改写的键可能消失。
  若切换前本地注册已被注销，则改为撤销新 Lease。所有撤销请求都在注册表锁外执行，快照读取无需等待 HTTP 返回。
  停止续约后，仍绑定在 Lease 上的键随其过期移除。

### Watch 回调与快照

初次查询成功时，`watch()` 在调用线程同步交付初始快照。后续事件由维护线程或显式调用 `poll_once()` 的线程交付。
同一个 Watch 从查询到整批回调结束只允许一次刷新，期间其他刷新跳过它。实例变更先发 `Removed`，
再发 `Added`。回调在注册表锁外执行，可重入注册表。`cancel_watch()` 无法撤回已取出的回调，
所以 Service Resolver 的回调只共享本次订阅的 `Snapshot`，不捕获解析器自身。

etcd 范围响应必须有正数 `header.revision`，不能报告错误或仍有后续结果。未指定 `count` 时按零处理。
发现查询核对总数与返回的键值条数，并要求键在查询前缀下且不重复。
缺失或损坏的范围响应不会替换已发布的快照。只有版本号的成功响应可交付空快照。

| 读取入口 | 调用方能据此判断什么 |
|---|---|
| `try_discover()` | 查询失败返回 `nullopt`，诊断见 `last_error()`。`discover()` 把失败也映射为空列表。服务发现跳过无法解码的记录，空快照不能证明注册键已释放。 |
| `registration_exists()` | 指定实例编号时查询对应键，省略编号时查询服务前缀。`true` 表示仍有注册键，`false` 表示查询成功且没有匹配键。查询失败或响应无效时返回 `nullopt`。只有 `false` 可以结束同名重启等待。 |
| `endpoints()` | 只读带锁缓存。初始查询未成功或正交付差分时，`watch_ready()` 为假，返回 `nullopt`。成功的空映射表示没有匹配端点。后续查询失败仍保留上一次完整快照。 |
| `endpoint()` 和 `endpoint(instance_id)` | 读取当前缓存，不等待整批交付。无参时在协议匹配的实例中取最高权重，同权重取编号字典序最小者。指定编号时只查该实例。两者都取首个匹配端点。 |

[`EtcdServiceRegistryTest`](../tests/cpp/framework/cluster/etcd_service_registry_test.cpp) 验证附属键续约和快照交付顺序，
[`ServiceRegistryTest`](../tests/cpp/framework/cluster/service_registry_test.cpp) 验证注销、实例选择和旧回调隔离。
[`RegistrationWaitTest`](../tests/cpp/framework/cluster/etcd_service_registry_test.cpp) 验证损坏值仍占用精确键，查询失败不会放行重启。
同名接替见 [`FriendJourneyTest`](../tests/cpp/game/friend/friend_journey_test.cpp) 的
`DelayedRenewalCannotReplaceOrRemoveTheNewFriendInstance`，使用真实 etcd 核对续约和注销后的可达性。

## 队列、帧线程与生命周期

| 入口 | 约束 | 测试 |
|---|---|---|
| [`BoundedQueue`](../framework/concurrency/include/realmmesh/concurrency/bounded_queue.hpp) | 容量必须大于零，互斥锁保护 FIFO 队列。满时 `try_push()` 返回 `false`，空时 `try_pop()` 返回 `nullopt`，都不等待队列状态变化。`drain(n)` 从队首一次取走至多 n 项。调用方处理拒绝。 | [`BoundedQueueTest`](../tests/cpp/framework/concurrency/bounded_queue_test.cpp) |
| [`FrameScheduler::run`](../framework/scheduler/include/realmmesh/scheduler/frame_scheduler.hpp) | 帧号从 1 开始，`delta` 固定。下次截止从上次截止累加，超时后逐帧追赶。观察者在回调后、睡眠前收到工作耗时，回调返回 `false` 的末帧也计入。 | [`FrameSchedulerTest`](../tests/cpp/framework/scheduler/frame_scheduler_test.cpp) |
| [`ServiceLifecycle::transition_to`](../framework/service/src/service_lifecycle.cpp) | 用原子比较交换提交迁移，竞争失败后按最新状态重验。允许 `Created → Initializing → Ready → Stopping → Stopped`，也可从 `Initializing` 直接进入 `Stopping`。其他迁移返回 `false`。 | [`ServiceLifecycleTest`](../tests/cpp/framework/service/service_lifecycle_test.cpp) |

[`LuaRuntime`](../framework/scripting/src/lua_runtime.cpp) 的加载、绑定、调用和热更新都在构造线程执行。
每个模块的 `_G` 指向自己的环境，读取未定义名称时回退到共享的受限标准库和 C++ 绑定。
候选脚本须编译、执行成功并返回表才替换旧模块。`reload_changed()` 记录失败文件的修改时间，
保留旧导出，等文件再次变更才自动重试。[`LuaRuntimeTest`](../tests/cpp/framework/scripting/lua_runtime_test.cpp)
验证跨线程拒绝和热更新失败后旧函数仍可调用。

## 竞速建连与长度帧

[`PreferredTransportConnector::connect`](../framework/network/src/client/preferred_transport_connector.cpp)
对每种协议取 `priority` 数值最小的候选。Staged Race 先尝试 QUIC，默认 350 毫秒后让 TLS/TCP 参与。
没有 QUIC 候选、该网络命中负缓存或 QUIC 提前返回可降级错误时，TLS/TCP 可立即开始。

[`permits_transport_fallback`](../framework/network/include/realmmesh/network/client/preferred_transport_connector.hpp)
只接受 `Unsupported`、`NetworkUnreachable` 和 `HandshakeTimeout`。仅后两种 QUIC 失败写入负缓存，
`network_changed()` 清空缓存。证书、ALPN、鉴权或协议错误一经处理就终止本轮。
[参考客户端的拨号器](../framework/network/src/client/tls_tcp_client_dialer.cpp) 对 QUIC 返回 `Unsupported`。

拨号线程共享结果，启动另一路前先释放结果锁。选出首个安全 Session、遇到终止错误或整轮超时后，
连接器请求停止并等待线程退出。借用的拨号器必须支持并发拨号并响应 `stop_token`，否则返回可能晚于截止。
[`PreferredTransportConnectorTest`](../tests/cpp/framework/network/client/preferred_transport_connector_test.cpp)
验证竞速、证书拒绝和网络变化后的重试。

[`IMessageTransport`](../framework/network/include/realmmesh/network/transport/message_transport.hpp)
在安全握手完成后发布 `SessionOpened`。`MessageReceived` 只交付去掉帧头的完整载荷。
[`LengthFieldCodec::try_decode`](../framework/network/src/codec/length_field_codec.cpp)
按 4 字节大端无符号整数读取载荷长度，长度不含帧头，允许空载荷。

| 结果 | 输入与后续处理 |
|---|---|
| `NeedMoreData` | 帧头或载荷不全，保留全部输入，等待更多字节。 |
| `FrameTooLarge` | 读到超限长度即返回，不分配载荷、不消费输入。Transport 关闭该 Session，重试同一个帧头仍会超限。 |
| `FrameReady` | 复制出这一帧的载荷，消费帧头和载荷。剩余字节可继续解码。 |

[`ByteBuffer`](../framework/network/src/core/byte_buffer.cpp) 的可读视图借用内部存储，追加或消费后要重新取得。
小量消费只移动游标，读完清空，仍有余量时读过至少 4 KiB 且达到缓冲区一半才搬移剩余字节。
[`LengthFieldCodecTest`](../tests/cpp/framework/network/codec/length_field_codec_test.cpp) 覆盖分段输入、连续帧和超限拒绝。

## Transport 的线程与所有权

[`EdgeRuntime`](../framework/edge/src/edge_runtime.cpp) 的 I/O 线程调用 `poll_once()`、`send()` 和 `close()`。
帧线程经有界队列收事件、提交命令。命令队列满时返回 `QueueResult::Full`，`Queued` 只表示命令已入队。
`try_reload_credentials()` 也遵循这条规则。
I/O 线程逐个执行 `reload_credentials()`，遇到首个失败即停止，先前已完成的替换不会回滚。

### MsQuic 回调

[`QuicTransport`](../framework/network/src/quic/quic_transport.cpp) 的回调把事件交给内部有界队列，
由 `poll_once()` 取走。只接受客户端发起的一条双向流。额外流、单向流或接收消息入队失败都会触发关闭。

| 对象 | 必须保持的所有权和顺序 |
|---|---|
| `ConnectionState` | `connections_` 持有共享指针。连接和流回调收到裸指针，先用 `find_connection()` 取得局部共享指针，保证处理期间即使移除表项，对象仍存活。 |
| `SendContext` | 持有帧字节和指向它们的 `QUIC_BUFFER`，只借用 `ConnectionState`。`StreamSend` 同步失败时撤销待发送字节计数并释放对象。成功后由 `SEND_COMPLETE` 回调接管、扣减计数并释放。 |
| 配置与关闭 | 新配置的交换与 `ConnectionSetConfiguration` 共用一把锁。关闭时先停止监听，调用 `RegistrationShutdown`，再关闭配置和注册，最后清空连接表并释放 API。 |

[`QuicTransportTest`](../tests/cpp/framework/network/quic/quic_transport_test.cpp) 验证单条安全流的消息往返。
只在[构建启用 QUIC](adr/0012-macos-local-quic.md) 时注册这组测试。

### TLS/TCP 与凭据替换

[`TlsTcpTransport`](../framework/network/src/tls/tls_tcp_transport.cpp) 由 Event Loop 驱动，
Linux 使用 epoll，macOS 使用 kqueue（[ADR-0001](adr/0001-compile-time-platform-backends.md)）。
I/O 线程独占连接表和 Session 索引。握手与收发遇到 `WantRead` 或 `WantWrite` 时按相应就绪条件重试。
启用单轮接收预算后，即使没有新的可读事件，下一轮也要继续处理 OpenSSL 中缓冲的输入。

[`TlsConnection::queue_frame`](../framework/network/src/tls/tls_connection.cpp) 连同帧头计算待发送字节，
超过高水位便拒绝。`flush_output()` 重试时保持原字节和长度，后追加的数据留到下一次写。
正常关闭通知与最后一批帧一起到达时，先交付已解出的帧，待输出排空后再关闭。

[`TlsServerContext`](../framework/network/src/tls/tls_server_context.cpp) 持有带单字节长度前缀的 ALPN 列表和
mTLS 客户端身份列表。OpenSSL 回调借用这些成员的地址，握手结束前必须保持它们有效。
`reload_credentials()` 先构造新上下文，失败时保留原上下文，成功后新接入使用新凭据，已完成握手的 Session 继续使用原凭据。
替换后旧 `TlsServerContext` 会析构。尚未完成的握手可能仍要访问旧回调参数，
即使 `SSL` 仍持有 `SSL_CTX`，这些成员的寿命也不会随之延长。

[`TlsTcpTransportTest`](../tests/cpp/framework/network/tls/tls_tcp_transport_test.cpp) 和
[`BoundedMutualTlsTest`](../tests/cpp/framework/network/tls/tls_mutual_auth_test.cpp)
分别验证握手与 ALPN、跨轮读取。这些用例未覆盖握手期间替换凭据。

## Envelope 与 Session Ticket

[`parse_envelope`](../game/common/src/envelope_codec.hpp) 在把长度转成 `int` 交给 Protobuf 前拒绝无法表示的输入，
并校验解析结果和协议版本。边缘协议规定的 64 KiB 上限作用于整个序列化 Envelope，
由[传输帧](protocol.md#传输帧)限制，具体监听可以设得更小。通用解析函数不会额外施加 64 KiB 限制。

[`edge_message_id`](../game/common/src/edge_protocol.cpp) 和 `edge_request_id()`
还要求消息编号属于现行边缘协议。探测成功只说明 Envelope 可识别。
具体解码函数还要精确匹配目标消息编号，检查内层长度并解析载荷。
[`EdgeProtocolTest`](../tests/cpp/game/common/session_ticket_test.cpp) 验证请求编号回读和错用解码函数时的拒绝。

[`SessionTicketCodec`](../game/common/src/session_ticket.cpp) 的唯一现行用途为 `EnterRealm`（3）。
[网关](../game/gateway/src/gateway_login_pipeline.cpp) 下发的票据绑定账号和 Realm，角色在入场后选择
（[ADR-0013](adr/0013-character-selection-in-realm.md)）。整数均为大端，括号内为字节数。

| 版本 | 字段顺序 |
|---|---|
| v1（70 字节） | 版本（1）、用途（1）、随机票据编号（16）、账号编号（8）、Realm 编号（4）、Unix 到期毫秒（8）、HMAC-SHA256（32） |
| v2（86 字节） | 在 v1 的票据编号后插入 `correlation_id`（16），版本改为 2 |

HMAC 覆盖认证标记前的全部明文字节，保密性由 Transport 提供。`validate()` 核对版本、精确长度、预期用途、
认证标记、非零账号和有效期，不消费票据。`SessionTickets::redeem()` 验证通过才调用
`TicketReplayGuard::consume()`。这张表按票据编号去重，由单个进程内的调用方串行使用。
只有 `now > expires_at + jws_clock_leeway` 才失效，清理已消费记录也使用同一条件。

[`RealmFrame`](../game/realm/src/realm_frame.cpp) 在兑换后另行核对目标 Realm。
[`SessionTicketTest`](../tests/cpp/game/common/session_ticket_test.cpp) 验证两个版本的长度、篡改拒绝、
用途不匹配时保留票据，以及时钟宽限期内的重放拒绝。

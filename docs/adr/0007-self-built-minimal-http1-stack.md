# HTTPS 服务栈自研最小 HTTP/1.1,不引入第三方服务端库

---
status: accepted
---

登录健全服与排队调度服需要监听 HTTPS,而 framework/network 只有 QUIC 与 TLS/TCP(长度帧)两种传输。选择在 `framework/network/http/` 自研有界 HTTP/1.1 解析与最小服务端,复用现有 reactor(编译期 epoll/kqueue)与 TlsServerContext(TLS 1.3 + ALPN),零新依赖。洪峰负载形态(keep-alive 轮询长连、潜在数十万 QPS)排除线程池阻塞模型;现有 `TlsConnection` 直接接受外部 `SSL_CTX*`,而候选库都自建 SSL_CTX 且无法注入(cpp-httplib 经核实连 ContextSetupCallback 都不能接管),固定 endpoint 集的 HTTP/1.1 子集只是几百行 codec 工作,与 `LengthFieldCodec` 同构。

## Considered Options

- **Boost.Beast**:被否。引入 Asio 的第二套事件循环模型,与现有 reactor 双后端策略(ADR-0001)冲突。
- **h2o**:被否。自带事件循环的服务器优先设计,拖入 h2/h3。
- **libevent/evhttp**:被否。自管事件循环与现有 reactor 重叠,HTTP 层陈旧,净收益为负。
- **cpp-httplib**:部分保留。阻塞线程池模型不适合洪峰监听,但继续承担 etcd 客户端与 /metrics 等内部低 QPS 职责。

## 2026-12-26 内部 etcd 客户端

跨虚拟机验收沿用 cpp-httplib 与已有 OpenSSL，HTTPS 客户端启用双向 TLS。头文件库
在所有使用方统一启用 OpenSSL，避免不同编译单元看到不同的类定义。每个客户端缓存
至多四条空闲连接，减少反复建连引发的超时。并发调用各自独占一条连接，锁不覆盖网络等待。

固定版本 cpp-httplib 在 TLS 写入后发现对端关闭时可能自动重发普通请求。etcd HTTPS 请求
统一显式使用 `Expect: 100-continue`，包括短请求，避免进入这条重发路径。
失败连接丢弃。事务是否提交仍由业务层按[权威状态回读](0006-stateless-queue-number.md)判定。
玩家侧 HTTPS 仍走原来的事件循环，不改变每号独立 TLS 建连的测量条件。

## Consequences

- 边缘 TLS 终结后回源明文/内网协议作为契约选项记录,但仅在边缘具备 EdDSA 验签能力的拓扑(Workers/Compute 类)成立,无该能力的边缘(如 Akamai)回退回源 HTTPS + 回源验签;选项不替代原生 HTTPS 监听能力。
- service_host 装配为加法式扩展(可选 HTTP listener,配置门控),不改 TransportFactory/IMessageTransport/QUIC 路径。

## 补记:挂起响应(#98)

原 handler 契约是「loop 线程同步返回响应,不得阻塞」,但健全服验签必须跑 Argon2 并查询 MongoDB 账号源,同步执行会把整个 poll 循环卡在单次验签上。补记后服务边增加挂起响应:handler 可返回 `HttpDeferred`,慢工作交给 loop 外的有界工作者,结果回到属主线程后经 `HttpServer::complete(token, response)` 补发。挂起期间该连接暂停解析后续流水线请求(已收字节留在缓冲,补发后按序继续),截止按 idle_timeout 计;对端半关闭(close_notify)不放弃该响应——连接改为只写、无待写时从 event loop 摘下(EOF 在水平触发下恒可读,不摘会空转),补发写完后再关闭;截止到期、连接出错或背压关闭后,迟到的 complete 返回 false。

事件循环仍由单个线程驱动。健全服的 `POST /v1/login/verify` 进入有界工作者，满额
立即回 `503` 和 `Retry-After`（code `1005`）。同步 `HttpHandler` 仍可用。

## 2026-12-26 排队调度服复用挂起响应

排队调度服的 `POST /v1/queue/tickets` 在身份校验后挂起，由单个工作者按序执行
[批量持久发号](0006-stateless-queue-number.md)。工作者只返回已确认的快照和发号
结果，由主循环签发号牌并完成响应。队列满或等待超时时回 `503` 和 `Retry-After`
（code `2002`）。健康检查、进度和号牌查询仍同步处理，连接上的后续请求按原顺序解析。

每次 `HttpServer::poll_once` 默认仍只等待一次事件。排队调度服每帧最多处理 12 轮，
只有第一轮可等待，后续轮次以零超时检查，遇空即结束。这样能处理同一帧内已就绪的
多批连接，同时为放行和指标采集保留执行机会。默认宿主帧率仍为 20 Hz，低负载请求
随本帧提交，写入完成后通常在下一帧补发。epoll 和 kqueue 每轮最多取 64 个事件，
同一连接的接收、握手和读取可能跨多轮。Linux 256 并发独立建连时，12 轮相对
8 轮能减少跨帧等待。该上限只影响网络处理，持久发号批次与放行额度分别控制。

`HttpServerConfig::listen_backlog` 默认沿用 TCP 监听器的 128。排队调度服单独请求
256，匹配一次可接收的取号请求上限。内核还会按本机限制裁剪。监听队列容纳等待
`accept` 的连接，满时客户端可能在握手阶段失败，只有已送达 HTTP 处理器的请求才能
收到上述繁忙响应。[Linux 对照](../research/queue-issuance-2026-12-26.md)记录了两种
队列长度下的重传和确认速率。

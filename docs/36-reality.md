# 36 · REALITY：看起来像别的网站的 TLS

## 1. 是什么

REALITY 是 TLS 1.3 的一种改法，服务器不需要自己的域名和证书：

- **自己的客户端**在 ClientHello 的 session id 里藏了一段只有服务器能解开的内容。服务器认出它，完成握手，得到一条加密连接。
- **其他人**（浏览器、扫描器、探测）被原样转发给一个真实网站，看到的就是那个网站，包括它真正的证书。

在 Rooftree 里它是 `Socket<Stream>` 的又一种流，和 `SslStream` 并列：上层代码不变，只换流的类型和握手函数。默认不编译，用 `-DREALITY=ON` 打开。

## 2. 核心组成

| 类 / 函数 | 作用 | 位置 |
|---|---|---|
| `RealityContext` | 一端的密钥和设置。`CreateServer` / `CreateClient` 返回 `Result`，错误里说明哪一项不对 | [RealityContext.h](../src/common/network/reality/RealityContext.h) |
| `RealityStream` | 流，成员和 `SslStream` 相同，多一个 `async_handshake(token)` | [RealityStream.h](../src/common/network/reality/RealityStream.h) |
| `AcceptReality(socket, then)` | 服务端握手的协程，和 `AcceptTls`（[17](17-connection-start.md)）写法相同 | 同上 |
| `RealityAccept` / `RealityConnect` | Go 库的 C 接口：交出 TCP 的 fd，拿回明文的 fd | [reality.go](../deps/reality/go/reality.go) |
| `client.handshake` | 客户端握手，按 Xray-core 的实现写的（MPL-2.0） | [client.go](../deps/reality/go/client.go) |

服务端：

```cpp
class MySocket final : public Net::Socket<Net::RealityStream> {
 public:
  // 默认值只是为了让 SocketMgr::CreateSocket 能编译，实际总由服务传入
  explicit MySocket(
      Net::IoContextTcpSocket&& socket,
      std::shared_ptr<Net::RealityContext const> context = nullptr)
      : Socket(std::move(socket), std::move(context)) {}

  void Start() override {
    SetDeadline(60s);
    Net::AcceptReality(*this, [](MySocket& socket) {
      socket.ClearDeadline();
      socket.StartReading();
    });
  }
};

auto context = Net::RealityContext::CreateServer({
    .ServerName = "www.example.com",
    .PrivateKey = "...",
    .ShortIds = {"0123456789abcdef"},
    .Target = "www.example.com:443"});
```

服务的 `CreateSocket` 把 context 传给 socket。客户端自己连上 TCP，用 `CreateClient` 的 context 构造 `RealityStream`，再调用 `async_handshake`。

密钥用 `xray x25519` 生成，或者只用 OpenSSL（先私钥，后公钥）：

```sh
openssl genpkey -algorithm X25519 -out key.pem
openssl pkey -in key.pem -outform DER | tail -c 32 | basenc --base64url | tr -d =
openssl pkey -in key.pem -pubout -outform DER | tail -c 32 | basenc --base64url | tr -d =
```

## 3. 关键实现

### 3.1 交出一个 fd，拿回一个 fd

协议部分用 Go 写的 [xtls/reality](https://github.com/XTLS/REALITY) 和 uTLS（让 ClientHello 和 Chrome 的一样），编译成静态库 `libreality.a`，和程序链接在一起。不开端口，也没有另外的进程。

```
客户端 ──TCP── [ Go：REALITY 加解密 ] ──socketpair── RealityStream ── Socket
```

`async_handshake` 把 TCP 的 fd `release()` 出来交给 Go，Go 立刻返回 `socketpair` 的一端，握手在后台进行。握手成功时，这一端先收到一个字节，之后都是明文；握手失败则直接读到结束。所以对 Asio 来说它只是一个普通的 Unix socket，`async_read_some`、`write_some`、`async_wait` 都照常工作，网络线程不会被 Go 阻塞。

代价是每个方向多一次内核拷贝和一次线程切换。

### 3.2 握手何时结束

失败的握手、陌生人的连接，对 C++ 来说都是"还没握手完"。陌生人会一直在和真实网站对话，直到它自己断开。因此结束它们的是 **`SetDeadline`**：时间到了 `Socket` 关闭明文这一端，Go 发现后关掉 TCP，连接就结束。上游的 REALITY 服务端自己对"连上来一句话不说"的客户端没有超时。

### 3.3 握手之后何时结束

C++ 关闭明文端后，Go 这边最多再等对方 30 秒（`lingerTimeout`），然后关掉 TCP。有一种情况要专门处理：对方不读数据，Go 卡在写上，就读不到明文端的关闭。所以写操作卡住时，`peerWriter` 每 5 秒用 `poll` 看一次明文端有没有 `POLLHUP`，有才开始给写计时。只要 C++ 没有关闭，写多久都可以，慢的客户端由 `Socket` 的写队列上限和超时来管。

### 3.4 客户端遇到真实网站的证书

密钥不对，或者连接被人转到了真实网站，客户端会拿到一张真的证书。这时如果立刻断开，在外面看来就是"握手完马上挂断"，浏览器不会这样。所以 `realSiteError.visit` 会像浏览器那样请求一次首页，读完再停几秒才关。C++ 这边不用等，握手立刻返回失败。Xray 会接着访问页面里的链接，这里只访问一页。

## 4. 线程与安全

- `RealityContext` 建好后不变，任意线程可用。连接只在握手开始前持有它。
- `RealityStream` 和别的流一样，属于连接所在的网络线程。
- Go 的运行时随程序启动，有自己的线程。它会安装 `SIGSEGV` 等同步信号的处理函数；不是 Go 代码引起的，会转给程序原来的处理函数。
- `run` 会接住它自己协程里的 panic，只断开那个连接。但 `reality.Server` 解析 ClientHello 和握手时另开了协程，上游在那里没有 `recover`：那里的 panic 会结束整个进程，Go 运行时的致命错误也一样。
- 程序里用了 Go 之后，不要 `fork()` 完继续运行（例如自己变成守护进程）：子进程里没有 Go 的线程。

## 5. 设计取舍

| 没有采用的做法 | Rooftree | 原因 |
|---|---|---|
| 用 C++ 重写协议 | 链接 Go 的实现 | 协议会变（2026 年 9 月起服务端要求 X25519MLKEM768），还要一直跟上 Chrome 的指纹；更新 `go.mod` 里的版本就行 |
| 编译精简的 sing-box 或 Xray | 只包 REALITY 这一层 | 只需要一层 TLS，不需要路由、入站、出站 |
| 另开一个进程，走本机端口 | 同一个进程，`socketpair` | 不用管理进程，也没有别人能连上的端口 |
| 默认编译 | `REALITY` 选项，默认关 | 需要 Go，会下载模块，程序会大十几 MB |

## 6. 常见的坑

- **没有设 deadline**：陌生人和不说话的客户端会一直占着连接。
- **目标网站不合适**：必须支持 TLS 1.3 和 X25519，并协商 ALPN（h2）。REALITY 的每条握手记录都要和目标网站的一样长，目标的太短就放不下。有的网站（例如 www.cloudflare.com）握不上手，换一个试试。
- **服务端刚启动时第一个客户端慢**：服务端要先探测目标网站，探测完之前连上来的客户端每次多等 5 秒。
- **握手失败只看到 `End of file`**：设环境变量 `REALITY_DEBUG=1`，原因会打到 stderr；`=2` 时服务端打印每一步，**包括会话密钥的一部分**，不要在线上开。
- **握手后设 `no_delay`**：这时流已经是 Unix socket，会返回错误。`SocketMgr` 在构造 socket 之前就设好了。
- **`write_some` 返回成功**：只表示 Go 收下了，不表示已经发到网络上。

## 7. 测试与示例

[tests/reality/test_Reality.cpp](../tests/reality/test_Reality.cpp)（标签 `[reality]`）：不连外网，用一个本机的 TLS 1.3 服务器充当真实网站。覆盖双向数据和结束、并发客户端、密钥或 short id 不对、陌生人看到真实网站、deadline 结束握手。

[deps/reality/go/reality_test.go](../deps/reality/go/reality_test.go)：只测 Go 这一侧，用普通 TCP 代替 REALITY，覆盖明文端关闭后连接怎样结束（对方不读、对方空闲、对方读得慢）。CTest 里叫 `reality.go`。

```sh
cmake -S . -B build -G Ninja -DREALITY=ON
cmake --build build --target tests
build/bin/tests "[reality]"
ctest --test-dir build -R reality.go
```

CI 不编译这个选项，改了这部分要在本机跑。

## 8. 思考题

1. 把 `echo_server` 改成 `Socket<RealityStream>`，用 `openssl s_client -connect localhost:端口 -servername 目标域名` 连上去，看看拿到的是谁的证书。
2. 为什么成功要用一个字节表示，而不是让 `async_wait(wait_read)` 直接返回？服务端先发数据的协议和客户端先发的协议各会怎样？
3. `OptionalSslStream` 用 `std::variant` 在明文和 TLS 之间选。如果要让一个服务同时支持 REALITY，应该怎么加？

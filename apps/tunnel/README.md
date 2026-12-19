# 内网穿透

把内网机器上的 TCP 服务（SSH、网页、远程桌面）经一台公网服务器开放出去。内网的机器主动连出去，所以不需要公网地址，也不用改路由器。

```
访客 ──TCP──> tunnel_server（公网）<══ 一条 TLS 连接 ══ tunnel_client（内网）──TCP──> 127.0.0.1:22
               端口 2222                  端口 7000
```

只转发 TCP。不支持 UDP、按域名分流和打洞直连：流量都经过公网服务器，速度受它的带宽限制。

## 1. 用起来

### 公网服务器

1. 给每个客户端生成一个 token。第一行填进客户端的配置，第二行填进服务器的配置，服务器只保存哈希：

```sh
./tunnel_server token
```

2. 把 `tunnel_server.yaml.dist` 复制成 `tunnel_server.yaml`，填 `Clients`：名字、`TokenSha256`、允许开的端口。
3. 启动。第一次会自动生成证书，并在日志里打印 `Fingerprint for the clients`，客户端要用：

```sh
./tunnel_server tunnel_server.yaml
```

4. 防火墙和云服务商的安全组放行控制端口（7000）和要开放的端口。

用 systemd 常驻：程序放 `/opt/tunnel/`，配置放 `/etc/tunnel/`，再装上单元文件：

```sh
useradd --system --shell /usr/sbin/nologin tunnel
cp deploy/tunnel-server.service /etc/systemd/system/
systemctl enable --now tunnel-server
```

### 内网机器

把 `tunnel_client.yaml.dist` 复制成 `tunnel_client.yaml`，填服务器地址、`Fingerprint`、名字、token，以及要转发的端口，然后启动：

```sh
./tunnel_client tunnel_client.yaml
```

配置里有 token，只让自己能读（Linux 上属主是运行它的用户，`chmod 600`）。Linux 用 `deploy/tunnel-client.service` 常驻。

**Windows** 用 MSYS2 编译（[docs/34](../../docs/34-layout-and-build.md)）。拿到没有 MSYS2 的机器上用时，要把它依赖的 DLL 放在旁边：

```sh
cp $(ldd tunnel_client.exe | awk '/ucrt64/{print $3}') 目标目录/
```

开机自启：在管理员终端里装成服务，装好会立即启动。崩溃后 5 秒自动重启。

```bat
tunnel_client.exe install C:\tunnel\tunnel_client.yaml
tunnel_client.exe uninstall
```

服务用权限很低的 `LocalService` 账号运行，这个账号要能读程序和配置。服务没有控制台，要看日志就在配置的 `Logger.root.Appenders` 里加上 `File`，并让 `LocalService` 能写那个目录。

### 连接

- SSH：`ssh -p 2222 用户@服务器`
- 网页：`http://服务器:8080/`
- 远程桌面：`mstsc /v:服务器:13389`

## 2. 安全

端口一开，全世界都能连，扫描器几分钟内就会来。

- **远程桌面必须限制来源**：在服务器配置的 `AllowFrom` 里写允许的地址。地址不固定时，把 `PublicBindIP` 设成 `127.0.0.1`，先用 SSH 登录公网服务器再转一次。注意 `AllowFrom` 管这个客户端的所有端口；要分开管就分成两个客户端。
- SSH 关掉密码登录，只用密钥。
- 网页没有加密：隧道这一段有 TLS，访客到服务器那一段没有。要 HTTPS，就让内网的网站自己提供，或者在公网服务器上用 nginx 等转到 `127.0.0.1` 的端口。
- 目标看到的来源地址都是 `tunnel_client` 所在的机器，真实地址在 `tunnel_client` 的日志里。fail2ban 之类按地址封禁的工具在内网这边不起作用。
- 客户端先验证服务器再发 token：按指纹，或者在指纹留空时像浏览器一样验证证书（域名必须在证书的 SAN 里）。指纹对不上就不连。
- 客户端只能开自己 `Ports` 里列出的端口。

## 3. 怎么工作的

| 文件 | 作用 |
|---|---|
| [core/Protocol.h](core/Protocol.h) | 帧的格式 |
| [core/Link.h](core/Link.h) | 隧道的一端：TLS 连接、轮流发送、心跳 |
| [core/Relay.h](core/Relay.h) | 一条被转发的连接：流量控制、半关闭 |
| [core/TunnelServer.h](core/TunnelServer.h)、[core/TunnelClient.h](core/TunnelClient.h) | 登录、开端口、连目标、重连 |
| [core/RateLimiter.h](core/RateLimiter.h) | 限速 |
| [core/TunnelConfig.h](core/TunnelConfig.h) | 读配置，写错了就报错，不用默认值代替 |
| [WindowsService.h](WindowsService.h) | Windows 服务 |

- **多路复用**：所有访客的连接都在一条 TLS 连接里，每条一个编号。发送时每条轮流发最多 16 KB，所以大文件下载不会把 SSH 的按键堵在后面。
- **流量控制**：每条连接每个方向有 1 MB 的窗口。一边写不动时，窗口不再补充，另一边就停止读它的 socket，再由 TCP 让真正的发送方慢下来。一条连接卡住不影响别的，内存也有上限。单条连接的最高速度是窗口除以往返时间，100 毫秒时约 80 Mbit/s。
- **半关闭**：一边发完了（FIN），在它之前的数据都送到后，另一边才收到结束；反方向可以继续。
- **断线**：每 10 秒一次心跳，30 秒什么都没收到就断开重连。重试间隔从 1 秒翻倍到 30 秒。断线时，正在进行的连接都会断。
- **端口被占用**：客户端每 10 秒再要一次，空出来就开上。
- **一个线程**跑 io_context，没有锁。没有用 `Net::Socket`：它每毫秒写一次，对游戏够用，隧道一来一回要经过四次，所以这里有数据就立刻写。

日志每 10 分钟和断开时，按端口打印连接数和两个方向的流量。

## 4. 测试

```sh
build/bin/tunnel-tests
```

`test_TunnelParts.cpp` 不用网络；`test_Tunnel.cpp` 在本机起服务器、客户端和目标，测大流量双向、半关闭、不读数据的访客、错误的 token 和指纹、重连、限速、陌生人连控制端口。

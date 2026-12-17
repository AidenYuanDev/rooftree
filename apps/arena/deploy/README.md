# arena 上线（准备好了，还没上线）

镜像、compose 和 `ship.sh` 都在这里，和博客的做法一样（[apps/blog/deploy/docker](../../blog/deploy/docker)）。**目前没有部署过，也没有开任何端口。** 上线前要定的事见最后一节。

## 主机上一次性的准备

和博客在同一台主机上，数据库用博客的 PostgreSQL（`127.0.0.1:5433`），给 arena 一个自己的库和用户：

```sh
docker compose -f /srv/blog/compose.yaml exec -T postgres psql -U blog -d rooftree_blog -c "CREATE ROLE arena LOGIN PASSWORD '...'"
docker compose -f /srv/blog/compose.yaml exec -T postgres psql -U blog -d rooftree_blog -c "CREATE DATABASE rooftree_arena OWNER arena"
```

目录和配置：

```sh
sudo install -d -m 755 /srv/arena
sudo install -d -m 755 /etc/arena
sudo cp arena.yaml.dist /etc/arena/arena.yaml          # 从 apps/arena/arena.yaml.dist
sudo install -m 600 arena.env.example /etc/arena/arena.env   # 填上数据库密码
```

`/etc/arena/arena.yaml` 里要改的：

| 键 | 值 |
|---|---|
| `Database.Arena.Host` / `Port` / `User` / `Name` | `127.0.0.1` / `5433` / `arena` / `rooftree_arena` |
| `Database.Arena.Password` | 留 `""`，密码在 `arena.env` 里覆盖它 |
| `Arena.Http.Port`、`Arena.WebSocket.Port`、`Arena.Kcp.Port` | 默认 8090、8091、8092（UDP），不要和博客的 80/443 冲突 |
| `Arena.WebSocket.PublicUrl` | 页面走 HTTPS 时要填 `wss://...`，见下 |

## 上线一次

```sh
apps/arena/deploy/ship.sh user@host
```

或者 GitHub Actions → Deploy arena → Run workflow（只有手动触发，CI 通过之后也不会自动部署）。它用博客的 `production` 环境里那三个 secret（同一台主机、同一把部署钥匙）。

## 上线前要定的事

- **端口**：arena 监听的端口对外开不开，由主机的防火墙和云厂商的安全组决定，这里什么都没改。要给玩家玩，要放行 TCP 8090、8091 和 UDP 8092（或者你改过的端口）。
- **HTTPS**：博客是 HTTPS，arena 的页面和 WebSocket 现在是明文。要么让 arena 的页面也走 HTTPS（反向代理到 8090/8091，`PublicUrl` 填 `wss://`），要么先只给 UE 客户端用 KCP。
- **数据**：账号和金币在 `rooftree_arena` 库里，博客的备份脚本只备份博客的库，要备份 arena 得加上。

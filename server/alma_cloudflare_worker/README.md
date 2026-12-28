# RemoteDeck 外网 5G 零知识端到端加密中继 (Alma-Relay Cloudflare Workers 版)

- **零网络改动**：电脑端仅主动发起 `443` 端口出站加密连接（完美兼容虚拟网卡智能分流，不改任何网卡、路由或防火墙）。
- **零知识端到端加密 (`AES-256-GCM`)**：256 位主密钥仅保存在你电脑本地与扫码链接 `#key=...` 锚点中（浏览器规范保证 `#` 后的密钥永远不会发给服务器或 Cloudflare），中继节点只转发 `0xEE` 密文二进制包，无法窥探任何画面或终端字符。
- **零待机流量**：Durable Objects WebSocket Hibernation 待机休眠，无人连接时电脑视频上传为 `0 KB/s`。

## 一行命令免费部署到你自己的 Cloudflare 账号

```powershell
cd server/alma_cloudflare_worker
npx wrangler deploy
```

部署后会输出一个自带绿锁 HTTPS 的域名（例如 `https://remotedeck-e2ee-relay.xxx.workers.dev`）。
将该域名粘贴到电脑弹出的 **RemoteDeck 扫码卡片 →「外网 5G (E2EE)」** 中点击「连接」，手机在任何 5G 外网扫生成的专属加密二维码即可秒连桌面与原生大字终端。

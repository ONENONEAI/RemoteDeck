# 单台云服务器最简部署方案（Go 信令 + coturn STUN/TURN + Docker Compose）

> [!NOTE]
> **方案目标**：仅用 **1 台入门级云服务器（2核2G / 2核4G，约 50–150 元/年）**，一次性跑通面向 **C++20 + 定制 `libwebrtc` + Qt 6** 的完整公网远控后端：**账号与设备管理、WebSocket 信令、STUN P2P 打洞、动态鉴权 TURN 兜底中继、自动 HTTPS/WSS（TLS 1.3）与局域网 WOL 协助调度**。

---

## 1. 单机容器与网络拓扑

```mermaid
flowchart TD
    Internet["公网客户端 (Qt 6 主控端 / Windows 被控端)"]

    subgraph CloudVM["单台云服务器 (Ubuntu 22.04 / 24.04 LTS · IPv4 + IPv6)"]
        subgraph DockerBridge["Docker Bridge 内部网络 (remotedeck_net)"]
            Caddy["Caddy 2 反向代理\n(自动申请/续期 Let's Encrypt TLS 1.3)"]
            GoServer["signaling-server (Go 1.23+)\n(REST API + WebSocket信令 + 动态TURN签发)"]
            DB["SQLite WAL / PostgreSQL\n(账号 / 设备绑定 / 审计日志)"]
        end

        Coturn["coturn (network_mode: host)\n(STUN 打洞 + TURN/TURNS 密文中继)"]
    end

    Internet -->|"HTTPS / WSS :443"| Caddy
    Caddy -->|"反向代理 HTTP/WS :8080"| GoServer
    GoServer <--> DB
    GoServer -.->|"共享 HMAC-SHA1 Secret\n(无网络调用, 纯算法签发临时凭证)"| Coturn
    Internet <-->|"STUN/TURN UDP&TCP :3478\nTURNS TLS :5349\nRelay UDP :50000-52000"| Coturn
```

> [!IMPORTANT]
> **为什么 `coturn` 必须用 `network_mode: host`？**
> 严禁在 `docker-compose.yml` 里用 `ports: - "50000-52000:50000-52000/udp"` 映射大段 UDP 端口！Docker 默认的 userland-proxy 会为每个端口创建大量进程与 iptables 规则，瞬间吃爆入门服务器的内存并导致网络抖动。采用 `host` 网络模式后，`coturn` 直接绑定宿主机网卡，零性能损耗。

---

## 2. 服务器选型与防火墙端口清单

### 2.1 最低与推荐硬件选配
| 维度 | 个人/小团队起步（M2） | 小规模公测（50–300 台设备） | 说明 |
| :--- | :--- | :--- | :--- |
| **CPU / 内存** | 2 核 2 GB | 2 核 4 GB | 信令与 coturn 均为低内存原生服务，空闲总内存 < 250 MB |
| **系统镜像** | Ubuntu 22.04 / 24.04 LTS | 同左 | 原生支持最新 Docker Compose v2 与 BBR 拥塞控制 |
| **网络与带宽** | **开通 IPv6** + 公网 IPv4（按流量计费弹性公网 IP，带宽上限拉到 30–100 Mbps） | 同左，就近选核心区（如华东/华南/华北 BGP） | **强烈建议按使用流量计费而非低固定带宽**（如 3M 固定带宽一旦触发中继就会卡死；按流量计费平时 P2P 不花钱，偶发中继时峰值又能跑满 30M 保证流畅） |
| **域名** | 1 个域名（如 `rtc.example.com`） | 同左 | 需配置 **A 记录（IPv4）** + **AAAA 记录（IPv6）**；Caddy 将自动签发免费 HTTPS 证书 |

### 2.2 云安全组 & 系统防火墙开放清单

| 协议与端口 | 用途 | 是否必需 |
| :--- | :--- | :---: |
| `TCP 80` | Let's Encrypt HTTP-01 自动签发证书 & 自动跳转 HTTPS | **必需** |
| `TCP 443` | HTTPS REST API + WSS 信令长连接 | **必需** |
| `UDP 3478` / `TCP 3478` | STUN NAT 探测 + 标准 TURN 中继入口 | **必需** |
| `TCP 5349` / `UDP 5349` | **TURNS（TLS 加密中继）**，穿透封禁 3478 的严格企业防火墙 | **强烈推荐** |
| `UDP 50000-52000` | TURN 中继媒体动态端口池（支持同时 1000+ 条中继流） | **必需** |

> **系统调优建议**：在云主机上开启 Linux TCP BBR 并调大 UDP 套接字缓冲（`/etc/sysctl.conf`）：
> ```bash
> net.core.default_qdisc = fq
> net.ipv4.tcp_congestion_control = bbr
> net.core.rmem_max = 16777216
> net.core.wmem_max = 16777216
> ```

---

## 3. Go 信令与设备控制协议规范

### 3.1 动态 TURN 凭证与连接信令时序

为了防止有人反编译客户端提取写死的 TURN 密码白嫖你的中继带宽，**绝不能在客户端内置静态 TURN 密码**。本方案采用 **RFC 8489 / `coturn` `use-auth-secret` 时间戳 HMAC 机制**：Go 服务端在用户鉴权后动态签发有效期为 **1 小时**的临时凭证。

```mermaid
sequenceDiagram
    participant C as Qt 6 主控端
    participant G as Go 信令/API 服务
    participant H as Windows 被控端
    participant T as coturn (STUN/TURN)

    H->>G: WSS /ws/v1?token=JWT (上线注册 DeviceID + 公钥 + FeatureFlags + LAN IP)
    C->>G: GET /api/v1/ice-servers (携带 JWT)
    G-->>C: 返回 STUN/TURN URL + 动态临时 username/credential (TTL 3600s)

    C->>G: WSS 发送 session.invite (target_device_id + auth_mode + features)
    G->>H: 转发 session.invite + 动态临时 ICE 凭证 + 主控IP属地
    Note over H: 托盘/弹窗强提醒 + 校验同账号或6位动态码

    H->>G: WSS 发送 session.accept (agreed_features)
    G->>C: 转发 session.accept

    C->>G: WSS 发送 webrtc.offer (SDP: H.265/AV1 + 自定义码率参数)
    G->>H: 转发 webrtc.offer
    H->>G: WSS 发送 webrtc.answer (SDP)
    G->>C: 转发 webrtc.answer

    par Trickle ICE 并发候选交换
        C<-->G: webrtc.ice_candidate (host / IPv6 / srflx / relay)
        H<-->G: webrtc.ice_candidate (host / IPv6 / srflx / relay)
        C-.->T: 仅 P2P 失败时使用临时凭证申请中继
        H-.->T: 仅 P2P 失败时使用临时凭证申请中继
    end

    Note over C,H: WebRTC DTLS-SRTP 握手完成 -> 端到端加密视音频与键鼠直通
```

### 3.2 REST API 契约（`/api/v1`）

| 方法与路径 | 功能 | 请求 / 响应核心字段 |
| :--- | :--- | :--- |
| `POST /api/v1/auth/login` | 账号登录 | 入参：`account`, `password` → 出参：`access_token (JWT)`, `refresh_token`, `user_id` |
| `POST /api/v1/devices/register` | 首次安装生成设备身份 | 入参：`machine_fp`, `hostname`, `os_version`, `ed25519_pubkey` → 出参：`device_id (9位数字)`, `device_secret` |
| `GET /api/v1/devices` | 获取“我的设备”列表 | 出参：`[{ device_id, alias, online, os, last_ip, lan_subnet, mac_addr, features }]` |
| `GET /api/v1/ice-servers` | 获取动态短期 STUN/TURN 凭证 | 出参：`{ ttl: 3600, ice_servers: [{ urls: ["stun:...", "turn:...", "turns:..."], username, credential }] }` |
| `POST /api/v1/devices/{id}/wol` | 触发局域网 WOL 唤醒 | 查找与目标 `mac_addr` 同局域网子网的在线设备，经 WSS 下发 `device.wol_dispatch` 指令 |

### 3.3 WebSocket 信令统一消息信封（`wss://rtc.example.com/ws/v1`）

一期采用可读性高、易调试的 **JSON**（单包 < 2 KB，对延迟零影响），字段命名与 V2.0 客户端接口一一对应：

```json
{
  "type": "session.invite",
  "seq": 1001,
  "session_id": "sess_01J9X8K2M4N6P8Q0",
  "from_device": "802194531",
  "to_device": "619382745",
  "ts": 1764903000123,
  "payload": {}
}
```

#### 核心消息类型定义表

| `type` 值 | 方向 | `payload` 核心字段说明 |
| :--- | :--- | :--- |
| `device.online` | 端 → 服务端 | `device_id`, `role ("host"\|"controller")`, `lan_ips: [...]`, `mac_addr`, `ed25519_pubkey`, `features: {"fps_144": 1, "file_trans": 4, "clipboard": 5, "hdr10": 1, "conpty": 1}` |
| `ping` / `pong` | 双向（每 25s） | `{ "ts": 1764903000 }`（服务端 65s 未收到心跳即标记离线并通知关注该设备的主控端） |
| `session.invite` | 主控 → 被控 | `auth_mode ("account"\|"temp_code")`, `temp_code_hash`（加盐哈希，不传明文）, `caller_name`, `caller_os`, `caller_ip_region`, `controller_features` |
| `session.accept` | 被控 → 主控 | `agreed_features`（双端能力交集）, `displays_summary`（显示器数量与主屏分辨率） |
| `session.reject` | 被控 → 主控 | `code`（`401_WRONG_CODE` / `403_USER_DENIED` / `409_BUSY` / `423_DEVICE_LOCKED`）, `message` |
| `webrtc.offer` | 主控 → 被控 | `sdp`（WebRTC Offer SDP，包含 H.265/H.264/AV1 能力与 DataChannel 声明） |
| `webrtc.answer` | 被控 → 主控 | `sdp`（WebRTC Answer SDP） |
| `webrtc.ice_candidate` | 双向 | `candidate`, `sdp_mid`, `sdp_mline_index`（支持 Trickle ICE 边收集边发送，缩短建连耗时） |
| `session.state` | 双向 | `state ("rebooting"\|"reconnecting"\|"relay_switching"\|"closed")`, `reason`（支持远程重启期间保持会话凭证不断开，开机即刻重连） |
| `device.wol_dispatch` | 服务端 → 同局域网在线节点 | `target_mac`, `broadcast_ip`（由同网段在线节点发出 UDP Port 9 Magic Packet） |

### 3.4 Go 服务端核心代码骨架（动态 TURN 签发 + 信令路由）

```go
package main

import (
	"crypto/hmac"
	"crypto/sha1"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"log"
	"net/http"
	"os"
	"sync"
	"time"

	"github.com/gorilla/websocket"
)

type Envelope struct {
	Type       string          `json:"type"`
	Seq        uint64          `json:"seq,omitempty"`
	SessionID  string          `json:"session_id,omitempty"`
	FromDevice string          `json:"from_device,omitempty"`
	ToDevice   string          `json:"to_device,omitempty"`
	Timestamp  int64           `json:"ts"`
	Payload    json.RawMessage `json:"payload,omitempty"`
}

// 1. 按 coturn use-auth-secret 规范生成动态短期 TURN 凭证（无需与 coturn 通信）
func generateTurnCredentials(deviceID, sharedSecret string, ttlSec int64) (string, string) {
	expireAt := time.Now().Unix() + ttlSec
	username := fmt.Sprintf("%d:%s", expireAt, deviceID)
	mac := hmac.New(sha1.New, []byte(sharedSecret))
	mac.Write([]byte(username))
	credential := base64.StdEncoding.EncodeToString(mac.Sum(nil))
	return username, credential
}

// 2. 轻量在线设备路由表（生产版补齐 JWT 鉴权与同账号归属校验）
type Hub struct {
	mu      sync.RWMutex
	clients map[string]*websocket.Conn
}

func (h *Hub) register(deviceID string, conn *websocket.Conn) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if old, ok := h.clients[deviceID]; ok {
		_ = old.Close()
	}
	h.clients[deviceID] = conn
}

func (h *Hub) unregister(deviceID string, conn *websocket.Conn) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if cur, ok := h.clients[deviceID]; ok && cur == conn {
		delete(h.clients, deviceID)
	}
}

func (h *Hub) forward(targetDeviceID string, raw []byte) bool {
	h.mu.RLock()
	conn, ok := h.clients[targetDeviceID]
	h.mu.RUnlock()
	if !ok {
		return false
	}
	_ = conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
	return conn.WriteMessage(websocket.TextMessage, raw) == nil
}

var upgrader = websocket.Upgrader{
	CheckOrigin: func(r *http.Request) bool { return true }, // 生产可按需收紧 Origin
}

func main() {
	domain := os.Getenv("RTC_DOMAIN")
	turnSecret := os.Getenv("TURN_SHARED_SECRET")
	hub := &Hub{clients: make(map[string]*websocket.Conn)}

	// 动态 ICE/TURN 凭证接口
	http.HandleFunc("/api/v1/ice-servers", func(w http.ResponseWriter, r *http.Request) {
		deviceID := r.URL.Query().Get("device_id") // 生产中应从已验签 JWT Claims 提取
		if deviceID == "" {
			http.Error(w, "missing device_id", http.StatusUnauthorized)
			return
		}
		user, cred := generateTurnCredentials(deviceID, turnSecret, 3600)
		resp := map[string]any{
			"ttl": 3600,
			"ice_servers": []map[string]any{
				{"urls": []string{fmt.Sprintf("stun:%s:3478", domain)}},
				{
					"urls": []string{
						fmt.Sprintf("turn:%s:3478?transport=udp", domain),
						fmt.Sprintf("turn:%s:3478?transport=tcp", domain),
						fmt.Sprintf("turns:%s:5349?transport=tcp", domain),
					},
					"username":   user,
					"credential": cred,
				},
			},
		}
		w.Header().Set("Content-Type", "application/json")
		_ = json.NewEncoder(w).Encode(resp)
	})

	// WebSocket 信令入口
	http.HandleFunc("/ws/v1", func(w http.ResponseWriter, r *http.Request) {
		deviceID := r.URL.Query().Get("device_id") // 生产中应验证 JWT Token
		if deviceID == "" {
			http.Error(w, "unauthorized", http.StatusUnauthorized)
			return
		}
		conn, err := upgrader.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		hub.register(deviceID, conn)
		defer func() {
			hub.unregister(deviceID, conn)
			_ = conn.Close()
		}()

		for {
			_, raw, err := conn.ReadMessage()
			if err != nil {
				break
			}
			var env Envelope
			if err := json.Unmarshal(raw, &env); err != nil {
				continue
			}
			if env.Type == "ping" {
				_ = conn.WriteJSON(Envelope{Type: "pong", Timestamp: time.Now().UnixMilli()})
				continue
			}
			// 强制覆盖发送方身份，防止伪造 from_device
			env.FromDevice = deviceID
			if env.ToDevice != "" {
				safeBytes, _ := json.Marshal(env)
				if !hub.forward(env.ToDevice, safeBytes) {
					_ = conn.WriteJSON(Envelope{
						Type:      "session.reject",
						SessionID: env.SessionID,
						Timestamp: time.Now().UnixMilli(),
						Payload:   json.RawMessage(`{"code":"404_OFFLINE","message":"target device offline"}`),
					})
				}
			}
		}
	})

	log.Println("Signaling server listening on :8080")
	log.Fatal(http.ListenAndServe(":8080", nil))
}
```

---

## 4. 一键部署文件清单（`/opt/remotedeck-server/`）

在云主机上创建如下目录结构：

```text
/opt/remotedeck-server/
├── .env                    # 域名、公网/内网IP、TURN共享密钥（切勿提交至Git）
├── docker-compose.yml      # 一键编排 Caddy + Go信令 + coturn
├── Caddyfile               # 自动 HTTPS / WSS 反向代理
├── turnserver.conf         # 生产加固版 coturn 配置（防私网NAT坑/防SSRF/防超支）
└── signaling/              # Go 服务端源码与 Dockerfile
```

### 4.1 `.env` 环境变量模板
```dotenv
# 你的解析域名（需同时配置 A 和 AAAA 记录）
RTC_DOMAIN=rtc.example.com

# 云服务器公网 IPv4（通过 curl ifconfig.me 查看）
PUBLIC_IPV4=1.2.3.4

# 云服务器私网 VPC IPv4（通过 ip -4 addr 查看，若直接绑定公网网卡则与上面一致）
PRIVATE_IPV4=172.16.0.10

# 使用 openssl rand -hex 32 生成的强随机密钥（Go 服务与 coturn 共用）
TURN_SHARED_SECRET=replace_with_64_char_hex_secret_generated_by_openssl_rand
```

### 4.2 `Caddyfile`（自动申请 TLS 1.3 证书 + WSS 反代）
```caddyfile
{$RTC_DOMAIN} {
    encode zstd gzip

    # WebSocket 信令与 REST API 统一代理至 Go 服务
    reverse_proxy /ws/* signaling:8080
    reverse_proxy /api/* signaling:8080

    # 安全响应头
    header {
        Strict-Transport-Security "max-age=31536000; includeSubDomains"
        X-Content-Type-Options "nosniff"
        -Server
    }
}
```

### 4.3 `turnserver.conf`（生产加固版，规避 3 大常见巨坑）

> [!WARNING]
> **避坑必看**：
> 1. **云主机 NAT 映射坑**：国内阿里云/腾讯云主机网卡默认只有私网 IP，必须设置 `external-ip=公网IP/私网IP`，否则 TURN 分配出的地址不可达！
> 2. **防 SSRF 攻击**：必须封堵内网保留 IP 段（`denied-peer-ip`），否则恶意用户可借你的 TURN 服务器访问你云主机内网的 Redis/数据库/元数据接口 `169.254.169.254`！
> 3. **防天价流量账单**：务必配置 `max-bps`（单路中继限速）和 `total-quota`（总并发分配上限）！

```ini
# 基础监听端口（STUN/TURN 3478 + TURNS TLS 5349）
listening-port=3478
tls-listening-port=5349

# 双栈监听（支持 IPv4 与 IPv6，最大化直连率）
listening-ip=0.0.0.0
listening-ip=::

# 【关键】云主机公网 EIP 与私网 VPC IP 映射（直接启动命令或此处替换为真实 IP）
# external-ip=1.2.3.4/172.16.0.10

# 中继媒体端口池（与云安全组 UDP 50000-52000 严格一致）
min-port=50000
max-port=52000

# 动态 HMAC-SHA1 短期凭证（与 Go 服务端 TURN_SHARED_SECRET 保持一致）
use-auth-secret
# static-auth-secret=通过 docker-compose command 参数从 .env 注入
realm=rtc.example.com
fingerprint

# 复用 Caddy 自动签发的 Let's Encrypt 证书以启用 TURNS (:5349)
cert=/caddy_certs/certificates/acme-v02.api.letsencrypt.org-directory/rtc.example.com/rtc.example.com.crt
pkey=/caddy_certs/certificates/acme-v02.api.letsencrypt.org-directory/rtc.example.com/rtc.example.com.key

# ================= 安全加固（防 SSRF 与暴力扫描）=================
no-multicast-peers
no-cli
no-tlsv1
no-tlsv1_1
denied-peer-ip=0.0.0.0-0.255.255.255
denied-peer-ip=10.0.0.0-10.255.255.255
denied-peer-ip=100.64.0.0-100.127.255.255
denied-peer-ip=127.0.0.0-127.255.255.255
denied-peer-ip=169.254.0.0-169.254.255.255
denied-peer-ip=172.16.0.0-172.31.255.255
denied-peer-ip=192.168.0.0-192.168.255.255
denied-peer-ip=::1
denied-peer-ip=fc00::-fdff:ffff:ffff:ffff:ffff:ffff:ffff:ffff
denied-peer-ip=fe80::-febf:ffff:ffff:ffff:ffff:ffff:ffff:ffff

# ================= 成本护栏（防中继账单爆炸）=================
# 单路中继带宽上限（单位: Bytes/s；1500000 ≈ 12 Mbps，足够 1080p60 流畅办公与轻度游戏）
max-bps=1500000
# 单用户最大并发中继数 & 全服最大中继会话数
user-quota=12
total-quota=200

# 日志输出到 stdout 便于 docker logs 查看
simple-log
log-file=stdout
```

### 4.4 `docker-compose.yml`（一键启动）
```yaml
services:
  caddy:
    image: caddy:2-alpine
    container_name: remotedeck-caddy
    restart: unless-stopped
    ports:
      - "80:80"
      - "443:443"
    environment:
      - RTC_DOMAIN=${RTC_DOMAIN}
    volumes:
      - ./Caddyfile:/etc/caddy/Caddyfile:ro
      - caddy_data:/data
      - caddy_config:/config
    networks:
      - remotedeck_net

  signaling:
    build: ./signaling
    container_name: remotedeck-signaling
    restart: unless-stopped
    environment:
      - RTC_DOMAIN=${RTC_DOMAIN}
      - TURN_SHARED_SECRET=${TURN_SHARED_SECRET}
    volumes:
      - ./data:/app/data
    networks:
      - remotedeck_net

  coturn:
    image: coturn/coturn:4.6-alpine
    container_name: remotedeck-coturn
    restart: unless-stopped
    # 必须使用 host 模式以支撑大段 UDP 中继端口与 IPv6
    network_mode: host
    volumes:
      - ./turnserver.conf:/etc/coturn/turnserver.conf:ro
      # 只读挂载 Caddy 证书目录供 TURNS (:5349) 自动复用
      - caddy_data:/caddy_certs:ro
    command:
      - "-c"
      - "/etc/coturn/turnserver.conf"
      - "--realm=${RTC_DOMAIN}"
      - "--static-auth-secret=${TURN_SHARED_SECRET}"
      - "--external-ip=${PUBLIC_IPV4}/${PRIVATE_IPV4}"

networks:
  remotedeck_net:
    driver: bridge

volumes:
  caddy_data:
  caddy_config:
```

### 4.5 `signaling/Dockerfile`（多阶段构建，镜像仅 ~15 MB）
```dockerfile
FROM golang:1.23-alpine AS builder
WORKDIR /src
COPY go.mod go.sum ./
RUN go mod download
COPY . .
RUN CGO_ENABLED=0 GOOS=linux go build -ldflags="-s -w" -o /out/signaling .

FROM alpine:3.20
RUN apk add --no-cache ca-certificates tzdata
WORKDIR /app
COPY --from=builder /out/signaling /app/signaling
EXPOSE 8080
ENTRYPOINT ["/app/signaling"]
```

---

## 5. 启动与三步验收检查清单

### 步骤 1：一键拉起服务
```bash
cd /opt/remotedeck-server
# 生成强随机 TURN 密钥写入 .env 后执行：
docker compose up -d --build
docker compose logs -f
```
确认 `caddy` 已自动签发 TLS 证书、`signaling` 监听 `:8080`、`coturn` 无端口占用或证书读取报错。

### 步骤 2：验收信令 API 与动态 TURN 凭证
```bash
# 1. 测试 HTTPS 与动态凭证接口
curl -s "https://rtc.example.com/api/v1/ice-servers?device_id=802194531" | jq .
```
预期返回包含 `stun:`、`turn:`（UDP/TCP）、`turns:`（5349）以及形如 `1764906600:802194531` 的短期 `username` 与 Base64 `credential`。

### 步骤 3：验收 STUN 打洞与 TURN 中继连通性
使用 WebRTC 官方在线测试工具（或命令行 `turnutils_uclient`）：
1. 填入步骤 2 返回的 `turn:rtc.example.com:3478`、`username`、`credential`。
2. **合格标准**：
   - 成功收集到 **`srflx`** 候选 → STUN 公网地址探测正常（支持 P2P 打洞）。
   - 成功收集到 **`relay`** 候选，且其 IP 显示为你的**云服务器公网 IP**（而非 `172.16.x.x` 私网 IP！）→ TURN 中继兜底与 NAT 映射配置完全正确。
   - 若本机有 IPv6，能看到公网 IPv6 **`host`** 候选 → 可绕开 IPv4 运营商级 NAT 实现零成本高带宽直连。

---

## 6. 运维成本防失控护栏（上线必配）

1. **云控制台流量/费用告警**：在云厂商控制台配置“单日流量超过 20 GB / 费用超过 20 元即短信告警，达到月预算上限自动限速或降级”。
2. **客户端策略联动**：主控端通过 `libwebrtc` 的 `RTCIceCandidatePairStats` 实时监测当前通道类型：
   - 若为 `host`（局域网/IPv6）或 `srflx`/`prflx`（P2P 直连）：放开最高自定义码率（30–500 Mbps）与 120/144 fps。
   - 若回落为 `relay`（中继转发）：在 OSD 角落柔和提示“当前为中继连接”，默认将码率锚定在高效办公区间（如 4–8 Mbps + 静态帧 0 编码），兼顾流畅与成本可控。
3. **证书热重载**：Caddy 每 60 天自动续期 Let's Encrypt 证书；在宿主机加一条每月执行一次的 cron：`0 4 1 * * docker kill -s USR2 remotedeck-coturn`（通知 `coturn` 优雅热加载新证书而不中断现有连接）。

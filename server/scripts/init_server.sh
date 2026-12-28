#!/usr/bin/env bash
set -euo pipefail

echo "=== RemoteDeck 单机服务器初始化 (Ubuntu 22.04/24.04) ==="

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SERVER_DIR="$(dirname "$SCRIPT_DIR")"
cd "$SERVER_DIR"

# 1. 开启 BBR 与大 UDP 缓冲（显著改善 WebRTC 弱网吞吐与抖动）
if [ "$EUID" -eq 0 ]; then
    cat <<'EOF' > /etc/sysctl.d/99-remotedeck.conf
net.core.default_qdisc = fq
net.ipv4.tcp_congestion_control = bbr
net.core.rmem_max = 16777216
net.core.wmem_max = 16777216
EOF
    sysctl --system >/dev/null

    # 2. 若启用 UFW，自动放行必要端口
    if command -v ufw >/dev/null 2>&1 && ufw status | grep -q "Status: active"; then
        ufw allow 80/tcp
        ufw allow 443/tcp
        ufw allow 3478/tcp
        ufw allow 3478/udp
        ufw allow 5349/tcp
        ufw allow 5349/udp
        ufw allow 50000:52000/udp
    fi
fi

# 3. 初始化 .env 并自动填充强随机密钥
if [ ! -f .env ]; then
    cp .env.example .env
    TURN_SEC="$(openssl rand -hex 32)"
    JWT_SEC="$(openssl rand -hex 32)"
    sed -i "s/^TURN_SHARED_SECRET=.*/TURN_SHARED_SECRET=${TURN_SEC}/" .env
    sed -i "s/^JWT_SECRET=.*/JWT_SECRET=${JWT_SEC}/" .env
    echo "[!] 已生成 .env 与强随机密钥，请先编辑 server/.env 填写真实 RTC_DOMAIN / PUBLIC_IPV4 / PRIVATE_IPV4 后再次运行本脚本！"
    exit 0
fi

if grep -q "rtc.example.com" .env || grep -q "replace_with_" .env; then
    echo "[!] 检测到 server/.env 中仍包含默认占位值，请先修改后再启动。"
    exit 1
fi

mkdir -p data
docker compose up -d --build
echo "=== 部署完成！可执行 docker compose logs -f 查看运行状态 ==="

# RemoteDeck

低延迟远程桌面与移动端控制工具：**C++20 核心引擎（零 Qt 依赖）+ Windows 硬件采集/编码被控端 + Qt 6 桌面主控端 + Go 浏览器/移动端 WebCodecs 网关 + Go 信令/TURN 服务端 + Cloudflare Workers 零知识 E2EE 中继**。

> **当前状态说明**
> - **已实现并可本地编译/运行**：Windows DXGI 硬件采集与 Media Foundation 硬件编码被控端（`host_windows`）、Qt 6 QML + `QQuickRhiItem` 桌面主控端（`client_qt`）、局域网直连传输与发现（`core`）、浏览器/手机 WebCodecs 网关 + 扫码配对 + 原生 ConPTY 终端（`web_gateway`）、Cloudflare Workers 零知识 `AES-256-GCM` 外网中继（`server/alma_cloudflare_worker`）、Go 信令/TURN 服务端与 Docker Compose 配置（`server/signaling`）。
> - **进行中**：原生 C++ `libwebrtc` 公网 P2P 传输后端默认关闭（`REMOTEDECK_WITH_LIBWEBRTC=OFF`），适配层接口与挂接点已在 `core/src/webrtc_transport.cpp` 预留。

## 目录结构

```text
RemoteDeck/
├── core/                            # 纯 C++20 跨平台内核（无锁队列、局域网传输、文件传输、延迟归因、WebRTC 适配接口）
├── host_windows/                    # Windows 被控端（CodecDetector、DXGI 采集、D3D11 CSC、MF 硬编、WASAPI、Win32 输入、ConPTY 桥、Session 0 服务）
├── client_qt/                       # Qt 6 桌面主控端（QML UI、QQuickRhiItem 渲染、MF 硬解、Raw Input、局域网发现）
├── web_gateway/                     # Go WebCodecs 浏览器/手机控制网关（扫码直连、原生 ConPTY 终端、AES-256-GCM E2EE 客户端）
├── server/
│   ├── signaling/                   # Go 信令/API/中继服务端 + 单元测试
│   ├── alma_cloudflare_worker/      # Cloudflare Workers Durable Objects 零知识 E2EE 中继（仅转发 0xEE 密文）
│   ├── docker-compose.yml           # 单台云服务器部署（Go 信令 + coturn + Caddy）
│   ├── turnserver.conf              # coturn 安全与防 SSRF 模板
│   └── scripts/init_server.sh       # 云主机初始化脚本
├── protocol/                        # Protobuf 契约 & C++20 二进制线协议头
├── docs/                            # 架构设计与单机云服务器部署文档
├── scripts/                         # Windows 开发环境配置、本地构建与静态校验脚本
├── CMakeLists.txt                   # 顶层 CMake（启用 MSVC /guard:cf、ASLR/DEP、PDB 路径脱敏）
└── CMakePresets.json                # MSVC x64 Ninja 构建预设
```

## 快速开始

### 1. 配置 Windows 本地开发环境（C++20 / Qt 6 / Go）

以管理员权限运行 PowerShell（默认将工具链安装至 `E:\tools`，按需修改脚本中的 `$ToolsRoot`）：

```powershell
powershell -ExecutionPolicy Bypass -File scripts\setup_windows_dev.ps1
```

### 2. 编译 Windows 被控端与 Qt 6 主控端（局域网直连，无需服务器）

```powershell
# 在 Developer PowerShell for VS 2022 中执行：
$env:CMAKE_PREFIX_PATH = 'E:\tools\Qt\6.8.1\msvc2022_64'
cmake --preset windows-msvc-relwithdebinfo
cmake --build --preset windows-msvc-relwithdebinfo
```

运行局域网直连：

```powershell
# 1. 硬件编解码能力探测（生成 encoder_codec_capability_cache.json）
.\build\windows-msvc-relwithdebinfo\bin\CodecDetector.exe

# 2. 启动 Windows 被控端（局域网监听模式）
.\build\windows-msvc-relwithdebinfo\bin\RemoteHost.exe --lan-port 48900 --fps 60 --bitrate 12000

# 3. 启动 Qt 6 主控端
.\build\windows-msvc-relwithdebinfo\bin\RemoteClient.exe
```

### 3. 浏览器 / 手机控制（WebCodecs 网关 + 可选外网 E2EE 中继）

```powershell
cd web_gateway
go build -o ..\build\windows-msvc-relwithdebinfo\bin\RemoteWebGateway.exe .
```

- 局域网扫码直连：运行 `start_mobile_bridge.bat` 或 `RemoteWebGateway.exe --spawn-host --open-qr`。
- 外网 5G 零知识端到端加密中继：详见 [server/alma_cloudflare_worker/README.md](server/alma_cloudflare_worker/README.md)，部署到自己的 Cloudflare Workers 账号后填入扫码页即可。

### 4. 部署单台云服务器（Go 信令 + coturn + Caddy）

详见 [docs/server_minimal_deployment_guide.md](docs/server_minimal_deployment_guide.md)：

```bash
cd server
cp .env.example .env
# 编辑 .env 填入域名、公网 IP、内网 IP 与强随机密钥
bash scripts/init_server.sh
```

## 测试与校验

```powershell
# 工程结构、CMake 加固项与 coturn 安全规则校验
python scripts/verify_project.py

# Go 信令服务端单元测试
cd server/signaling && go test -v ./...

# Go Web 网关、QR 码、E2EE 加密与终端状态识别测试
cd web_gateway && go test -v ./...
```

## 开源协议

本项目基于 [MIT License](LICENSE) 开源。

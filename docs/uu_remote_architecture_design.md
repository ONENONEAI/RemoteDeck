# 跨平台低延迟远程桌面控制工具：产品设计与技术架构方案（V2.0 · C++ / Qt 版）

> [!NOTE]
> **版本说明（V2.0）**：在初版架构基础上，结合工业级远程桌面实战架构特征进行了全面校验与工程化补全（洁净室独立设计，聚焦通用跨平台远程桌面核心能力，不包含特定厂商生态模块）。
> **技术路线**：核心串流与传输引擎采用 **C++20 独立动态库（零 Qt 依赖）**，桌面端采用 **Qt 6（原生 UI + 硬件渲染，预留 WebView2 混合扩展）**；**一期（MVP）聚焦 Windows 被控端 + 高清低延迟串流 + 精准键鼠控制 + 多屏幕识别与切换**，完整覆盖后续双向文件传输、远程电源管理、四大虚拟设备驱动及全终端（手机/平板/电脑/TV）互通演进。

---

## 1. 产品设计规划（PRD 核心摘要）

### 1.1 核心体验目标（对标商业级远程工具）

| 指标维度 | 办公/协助模式目标 | 影音/高帧游戏串流目标 | 说明 |
| :--- | :--- | :--- | :--- |
| **端到端延迟（Glass-to-Glass）** | 局域网 < 18 ms / 公网 P2P < 40 ms | 局域网 < 12 ms / 公网 P2P < 28 ms | 从被控端画面变化到主控端屏幕显示 |
| **分辨率与帧率** | 自适应最高 4K @ 30–60 fps（静止降帧省流） | 最高 4K @ 60–144 fps / 2K @ 144 fps | 支持自定义码率上限（最高 100–500 Mbps）与档位一键切换 |
| **色彩与清晰度** | 支持 YUV 4:4:4 无损锐利文字模式、HiDPI 缩放 | 支持 10-bit HDR10 / YUV 4:2:0 高效编码 | 办公重小字清晰，游戏重高帧流畅 |
| **P2P 直连成功率** | ≥ 80%（全锥/受限锥/端口受限 NAT + IPv6） | 同左，对称 NAT 自动无缝回落中继并支持热切 | 首帧出图目标 < 1.5 s |
| **资源占用（被控端）** | 待机 CPU < 0.5%、内存 < 45 MB | 1080p60 硬编 CPU < 3%、GPU < 8% | 零拷贝 GPU 管线 + MMCSS 调度不抢占游戏 |
| **安全与隐私** | 全程 E2EE + 每次连接强提醒 + 断开自动锁屏 | 同左 + 增强型隐私屏保 + 客户端防改锁定 | 中继零知识，物理机主人拥有最高接管权 |

### 1.2 功能全景与版本化能力协商（Feature Flags）

商业级远程工具普遍存在**主控端与被控端版本不一致**的现实问题。本架构在握手阶段引入**版本化能力开关表（Feature Flag Negotiation）**——例如 `file_trans_v1..v4`、`clipboard_v1..v5`、`fps_144`、`screen_hdr`、`screen_privacy_enhanced`，双方取能力交集动态渲染 UI 与激活通道，确保向前/向后平滑兼容。

| 功能域 | 一期核心（P0 · Windows MVP） | 二期完善（P1 · 办公与运维） | 三期扩展（P2 · 多端与游戏生态） |
| :--- | :--- | :--- | :--- |
| **连接与设备管理** | 账号设备列表一键直连、9 位设备码+动态密码、局域网发现、Feature Flag 能力协商 | 无人值守开机自启、断开自动锁屏（`disconnect_lock`）、客户端防改锁定（`device_lock`）、远程自动解锁（`auto_unlock`） | 手机/平板/TV 扫码快连、多端同时管理、应用窗口模式（Remote App） |
| **画面串流** | DXGI 零拷贝采集、NVENC/AMF/QSV 硬编、画质/帧率/自定义码率、OSD 与**卡顿归因诊断（`delay_reason`）** | 静态画面智能降帧、4:4:4 文本锐利模式、虚拟显示器（关屏可用/超级屏 `2560×1600`） | HDR10 10-bit 透传、90/144 fps 高刷、无线副屏（平板扩展为电脑副屏） |
| **音频传输** | 预留通道（M2 合入 WASAPI 环回 + Opus） | 虚拟声卡实现被控端静音（`remote_mute`）+ 主控端麦克风直连透传 | 多声道与回声消除优化 |
| **操控体验** | 绝对/相对鼠标（智能鼠标模式）、物理扫描码键盘、`Ctrl+Alt+Del` 与 UAC 穿透、光标分离 | 双向剪贴板同步（文本/图片）+ **剪贴板邀请码自动识别** + 快捷键工具栏 | 虚拟 HID 键鼠驱动、ViGEmBus 游戏手柄直连、移动端多点触控与虚拟键位 |
| **多屏与窗口** | 多显示器识别、悬浮条一键无缝热切换单屏/多屏、HiDPI 缩放适配 | 多屏分窗/合并同看、单应用窗口裁剪捕获 | 移动设备扩展副屏（Second Screen） |
| **办公与设备管理** | 预留独立可靠数据通道 | 高速双向文件传输（拖拽悬浮窗/目录浏览/断点续传）、远程关机/重启/WOL、**ConPTY 轻量远程终端** | 远程协助白板批注（Annotation）、批量运维管理 |
| **隐私与安全** | TLS 1.3 信令 + DTLS-SRTP/Noise 端到端加密、连接强提醒悬浮条、一键急停 | **增强型隐私屏保**（黑屏 + 支持上传自定义屏保壁纸）、本地加密审计日志 | 只读观看协助模式、细粒度权限管控 |

### 1.3 免配置极简连接交互流
1. **我的设备（同账号免配直连）**：主被控登录同一账号后，主控端直接展示设备卡片（在线状态、系统类型、网络延迟），点击即秒连（支持设置独立安全密码二次保护）。
2. **临时协助（设备码 + 智能剪贴板识别）**：复制对方的 9 位设备 ID 后切回主控端，自动识别剪贴板并提示一键填入；被控端弹出醒目确认卡（展示对方昵称、设备类型、IP 属地）或凭 6 位动态密码放行。

---

## 2. 总体系统架构设计

### 2.1 工业级多进程与端云协同架构图

```mermaid
flowchart TD
    subgraph Clients["多终端主控侧 (一期聚焦 Qt 桌面端)"]
        QtClient["RemoteClient.exe (Qt 6 原生 UI + 可选 WebView2)"]
        RendererIPC["renderer_ipc.dll (独立渲染/输入 IPC 解耦层)"]
        FutureClient["后续扩展端 (Android / iOS / TV / macOS)"]
    end

    subgraph Cloud["云端控制与转发集群"]
        ApiGw["API 网关 & 账号/设备/能力开关服务"]
        Signal["信令服务 (WebSocket / TLS 1.3)"]
        Stun["STUN / ICE NAT 探测节点"]
        Relay["多线边缘中继 Relay / TURN 节点"]
    end

    subgraph WinHost["Windows 被控端 (工业级多进程隔离矩阵)"]
        Service["RemoteService.exe (Session 0 / SYSTEM 服务)"]
        Healthd["RemoteHealthd.exe (独立会话守护与保活进程)"]
        HostCore["RemoteHost.exe + streamer.dll (采集/硬编/数据面)"]
        Detector["CodecDetector.exe (独立 GPU 编解码能力探测子进程)"]
        ConPTY["conpty_bridge.exe (按需拉起: 跨会话伪终端桥)"]
        DriverHelper["DriverHelper.exe (按需静默驱动安装/卸载工具)"]
        HostUI["托盘与安全提醒 UI (独立轻量进程)"]
    end

    QtClient -->|"HTTPS 登录/设备列表/配置"| ApiGw
    QtClient <-->|"WSS 呼叫/SDP/Feature交换"| Signal
    QtClient -.->|"UDP 公网地址探测"| Stun
    QtClient <-->|"IPC"| RendererIPC

    Service <-->|"WSS 长连接保活"| Signal
    Healthd -.->|"WTSEnumerateSessions 监控拉起"| HostCore
    Service <-->|"Named Pipe + CreateProcessAsUserW"| HostCore
    HostCore -.->|"启动/变更显卡时隔离探测"| Detector
    HostCore -.->|"按需调用 SetupAPI"| DriverHelper
    HostCore -.->|"按需拉起"| ConPTY
    HostUI <-->|"本地 IPC"| Service

    QtClient <==>|"优先 LAN / P2P UDP 直连 (E2EE)"| HostCore
    QtClient <==>|"对称 NAT 无缝回落中继 (零知识密文)"| Relay
    Relay <==>|"密文转发"| HostCore
```

### 2.2 精细化多进程隔离设计（为什么不能做成单进程？）

商业级 Windows 远程软件稳定性的核心，在于把**特权保活、高危驱动探测、高负载串流、渲染 UI**彻底隔离在独立进程边界内：

| 组件进程/库 | 运行上下文 | 核心职责 | 工程隔离价值 |
| :--- | :--- | :--- | :--- |
| **`RemoteService.exe`** | Session 0 (`SYSTEM`) | 开机自启、信令保活、`WTSQueryUserToken` + `CreateProcessAsUserW` 跨会话拉起采集进程、`SendSAS` 触发 `Ctrl+Alt+Del`、关机/重启 | 彻底解决 **UAC 提权弹窗黑屏/无法点击**、**锁屏界面（Winlogon）操控**与多用户切换 |
| **`RemoteHealthd.exe`** | 守护上下文 | `WTSEnumerateSessions` 监听桌面切换与服务/主进程健康状态，异常僵死时自动恢复 | 避免主进程与守护进程互锁，提升 7×24 小时无人值守在线率 |
| **`RemoteHost.exe`** | 活跃用户 Session（高权限） | 装载 `streamer.dll` 执行 DXGI 采集、硬编、WASAPI 音频、键鼠注入、显示拓扑控制（`QueryDisplayConfig`/`SetDisplayConfig`） | 仅在有远程会话时初始化 GPU 与编解码资源，空闲时极低占用 |
| **`streamer.dll`** | 核心引擎动态库（纯 C++20） | 统一封装采集、硬编/硬解、网络传输与渲染管线；分别导出主控接口 `ExchangeControllerInterface` 与被控接口 `ExchangeControlledInterface` | **主控与被控共用一套核心引擎**，大幅降低协议漂移与重复维护成本 |
| **`CodecDetector.exe`** | 短生命周期独立子进程 | 独立探测本机显卡的 NVENC/AMF/QSV 编解码能力（分辨率、Chroma、10-bit、HDR），结果写入 `encoder/decoder_codec_capability_cache.json` | **极其关键的防闪退设计**：大量老旧/魔改显卡驱动在探测硬件编码器时会直接触发进程崩溃（Access Violation）；放入独立子进程后，主程序仅需捕获退出码即可拉黑故障编码器并安全回退，绝不闪退！ |
| **`DriverHelper.exe`** | 按需提权子进程 | 封装 `SetupAPI` / `newdev.dll` 与签名校验，在用户首次开启虚拟屏、虚拟声卡、虚拟输入或手柄时按需安装/清理内核驱动 | 避免软件初次安装时一股脑强装大量内核驱动引发杀软拦截或蓝屏风险 |
| **`conpty_bridge.exe`** | 按需跨会话子进程 | 封装 Windows `CreatePseudoConsole`（ConPTY），承载轻量化远程命令行会话 | 与视频流彻底解耦，几十 KB/s 即可流畅执行命令行运维 |
| **`renderer_ipc.dll`** | 渲染与输入解耦库 | 隔离主 UI 与高性能渲染/输入模块（导出帧发送、截图、输入事件与系统操作接口） | 防止渲染异常拖垮主控面板，同时便于多窗口（多屏分窗）管理 |

---

## 3. Windows 被控端核心：超低延迟视频与音频管线

### 3.1 全链路 GPU 零拷贝（Zero-Copy）+ MMCSS 实时调度

延迟与资源占用的头号杀手是 **GPU → CPU 显存回读（Readback）** 与 **高负载游戏抢占 CPU 线程调度**。本架构强制要求画面全程驻留于 GPU 显存，并对关键媒体线程启用 Windows **MMCSS（`avrt.dll`）** 实时优先级保护：

```mermaid
flowchart LR
    DXGI["DXGI Desktop Duplication\n(IDXGIOutput6 -> Output5 -> Output1)"] -->|"ID3D11Texture2D 显存直传"| Shader["D3D11 Compute Shader\n(缩放 / 锐化 / BGRA转NV12或P010)"]
    Shader -->|"GPU 显存直入"| Enc["原生硬件编码器\n(NVENC / AMF / QSV)"]
    Enc -->|"Annex-B NALU"| Net["传输引擎\n(定制 libwebrtc 或 UDP+FEC)"]
    Net -->|"解包 / 抗丢包 / 解密"| Dec["主控硬解\n(D3D11VA / VideoToolbox)"]
    Dec -->|"NV12/P010 显存纹理"| Render["Qt 6 QRhi / D3D11 SwapChain\n(Flip Discard + AllowTearing)"]
```

- **MMCSS 实时调度保障（`avrt.dll`）**：
  - 在画面采集线程、编码调度线程、音频采集线程、网络收发线程启动时调用 `AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex)`（游戏串流模式可用 `L"Games"`）。
  - 当被控端运行大型 3A 游戏导致 CPU 占用率高达 95%+ 时，MMCSS 可保证串流关键线程仍按周期准时抢占执行，彻底消除画面周期性卡顿。

### 3.2 屏幕采集分层与降级策略（`ICaptureSource`）

| 优先级 | 采集技术 | 关键实现与降级逻辑 | 适用场景 |
| :--- | :--- | :--- | :--- |
| **P1 主力** | **DXGI Desktop Duplication** | 严格按接口能力逐级探测降级：<br>1. `IDXGIOutput6`（检测 HDR10 色彩空间与 `DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020`）<br>2. `IDXGIOutput5`（`DuplicateOutput1` 指定支持格式，兼容高色深）<br>3. `IDXGIOutput1`（标准 8-bit BGRA 桌面复制）<br>原生利用 **Dirty Rects（脏矩形）** 与 **Move Rects**，静止办公画面零编码 | 全局桌面、高帧游戏、HDR 画面 |
| **P2 窗口级** | **Windows.Graphics.Capture (WGC) / `CroppedWindowCapturer`** | 支持单应用窗口捕获（Remote App 模式）及特定全屏兼容补充；通过 `IsBorderRequired(false)` 隐藏黄色系统边框 | 单软件远程协助、绕过特定隐私黑窗 |
| **P3 兜底** | **GDI `BitBlt` / `CreateDIBSection`** | 仅当无显卡驱动（安全模式、微软基本显示适配器）或会话异常时启用，自动限帧 15–30 fps | 极端故障环境兜底恢复 |

#### 光标分离技术（Cursor Separation）
- 从 `IDXGIOutputDuplication::GetFramePointerShape` 单独提取光标位图（Hash 去重缓存）与位置坐标；主控端本地硬件光标实时绘制，消除光标拖影并减少 1–2 帧感知延迟。
- 当被控端进入 FPS 游戏（系统隐藏光标并锁定中心）时，自动通知主控端隐藏本地光标并切换为相对鼠标模式。

### 3.3 GPU 硬件编码器矩阵与能力缓存（`IVideoEncoder`）

- **能力探测与远程熔断机制**：
  - 每次系统启动或检测显卡驱动版本变化时，拉起 `CodecDetector.exe` 逐一试跑 NVENC / AMF / QSV 的 H.264、H.265（含 10-bit 与 4:4:4）以及 AV1，结果持久化到 `encoder_codec_capability_cache.json` / `decoder_codec_capability_cache.json`。
  - 支持统一配置开关与云端黑名单降级（`disable_h265_codec`、`disable_nvenc_encoder`、`disable_amf_encoder`、`disable_qsv_encoder`），遇到已知 Bug 驱动版本时自动跳过问题编码器。
- **三家原生低延迟配置**：
  - **NVIDIA（NVENC SDK）**：直接输入 `ID3D11Texture2D`，Preset `P1–P4` + `NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY`，**`frameIntervalP = 1`（禁 B 帧）**，开启 `enableIntraRefresh`，支持运行时调用 `NvEncReconfigureEncoder` 无闪烁动态改码率/帧率/VBV。
  - **AMD（AMF SDK）**：`ULTRA_LOW_LATENCY` 模式、0 B 帧、`AMFSurface` 零拷贝绑定 D3D11 纹理。
  - **Intel（oneVPL / QSV + IGCL）**：`AsyncDepth = 1`、`GopRefDist = 1`、`LowDelayBRC = ON`。
  - **软件编码兜底**：仅在无硬编环境使用 BSD 许可的 **OpenH264**（规避 x264 GPL 许可风险）。
- **编码标准协商顺序**：`H.265 / HEVC`（当前跨端硬编/硬解兼容性、4K/10-bit/4:4:4 综合最稳主力）→ `AV1`（双端均具备新一代硬编硬解时优先启用，极低码率高清晰）→ `H.264 / AVC`（100% 通用兼容保底）。

### 3.4 多屏幕、虚拟屏、超级屏与无线副屏

1. **物理多屏识别与零断连热切换**：
   - 使用 `QueryDisplayConfig` / `SetDisplayConfig`（CCD API）+ `IDXGIAdapter1::EnumOutputs` 精确获取多屏拓扑、负坐标偏移、DPI 与刷新率。
   - 切换屏幕时仅重建目标 `IDXGIOutputDuplication` 并下发 IDR 关键帧，150 ms 内完成无缝热切换，且支持多屏分窗（每个物理屏一个主控窗口）或合并同看。
2. **IddCx 虚拟显示器体系（二期重点，一期预留接口）**：
   - **自动虚拟屏（无头模式）**：当远程发起且被控端关闭/未接物理显示器时自动创建虚拟屏，所有窗口自动迁移至虚拟屏，远程断开后自动卸载并恢复物理显示器原状。
   - **超级屏（Super Screen）**：一键拉起高分辨率高刷虚拟屏（如默认 `2560×1600 @ 120/144 Hz` 或完全贴合主控端手机/平板/MacBook 屏幕比例与像素密度），消除黑边并突破物理旧显示器 1080p60 瓶颈。
   - **无线副屏（Second Screen）**：将平板/手机端作为 Windows 主机的扩展副屏使用，打造移动双屏办公体验。

### 3.5 双向低延迟音频管线（WASAPI + 虚拟声卡 + Opus）

- **下行（被控端声音 → 主控端）**：Windows **WASAPI Loopback**（Event-Driven，10 ms 帧长）+ **Opus**（48 kHz 立体声，开启 `EnableFec`、`EnableDtx` 与动态带宽调整）。
- **被控端静音（`remote_mute`）与上行麦克风直连（`device_microphone`）**：
  - 二期配套轻量虚拟声卡驱动（WDM/WaveRT 音频端点 + `SetupAPI`/`DeviceIoControl` 管控 SDK），远程连接时将音频路由至虚拟声卡，实现“主控端听音清晰、被控端物理音箱彻底静音”；同时将主控端采集的麦克风语音注入被控端虚拟麦克风设备，支持远程语音会议与游戏连麦。

### 3.6 端到端延迟预算模型与卡顿归因诊断

玻璃到玻璃总延迟（Glass-to-Glass Latency）可量化为：

$$T_{\text{total}} = T_{\text{cap}} + T_{\text{csc}} + T_{\text{enc}} + \frac{\text{RTT}}{2} + T_{\text{jitter}} + T_{\text{dec}} + T_{\text{present}}$$

| 阶段 | 符号 | 局域网目标 (60/120fps) | 同城公网 P2P 目标 | 归因监控指标（`delay_reason`） |
| :--- | :---: | :---: | :---: | :--- |
| DXGI 采集等待 | $T_{\text{cap}}$ | 1.0–2.0 ms | 1.0–2.0 ms | 采集帧间隔异常 → 提示被控端 GPU/驱动阻塞 |
| 显存色彩转换 | $T_{\text{csc}}$ | 0.4–0.8 ms | 0.4–0.8 ms | D3D11 Timestamp Query 耗时监控 |
| 硬件编码耗时 | $T_{\text{enc}}$ | 2.0–3.5 ms | 2.0–3.5 ms | 单帧编码 > 12 ms → 提示“被控端性能受限，建议降分辨率/帧率” |
| 单向网络传输 | $\text{RTT}/2$ | 0.5–1.5 ms | 8.0–15.0 ms | RTT 突增或丢包 > 3% → 提示“网络延迟波动，建议切换低码率” |
| 抖动与 FEC 缓冲 | $T_{\text{jitter}}$ | 0.5–1.0 ms | 2.0–4.0 ms | 接收端抖动队列深度监控 |
| 硬件解码耗时 | $T_{\text{dec}}$ | 1.5–3.0 ms | 1.5–3.0 ms | 硬解回退软解或耗时 > 10 ms → 提示“主控端解码性能不足” |
| 渲染与上屏 | $T_{\text{present}}$ | 1.5–3.0 ms | 1.5–3.0 ms | Flip Discard + `AllowTearing` 降低 1 帧合成缓冲 |
| **总延迟合计** | **$T_{\text{total}}$** | **~7.5–14.8 ms** | **~16.9–31.8 ms** | **实时 OSD 分段耗时拆解，一眼定位卡顿根因** |

---

## 4. 键鼠操控与四大虚拟外设演进体系

### 4.1 双模式鼠标与智能切换
- **绝对模式（办公默认）**：主控端鼠标坐标归一化为 `[0, 65535]`，按目标显示器在虚拟桌面中的真实矩形（兼容多屏负坐标与异构 DPI）映射注入。
- **相对模式（3D/FPS 游戏）**：主控端通过 **Raw Input (`RegisterRawInputDevices` / `GetRawInputData`)** + 光标锁定捕获传感器原始位移 `(dx, dy)`，被控端注入相对位移，彻底避免视角漂移与撞边锁死。
- **智能鼠标模式（`smart_mouse`）**：实时监测被控端光标显示/隐藏状态与鼠标限域变化，进入游戏第一人称视角自动切相对模式、呼出背包/菜单自动切回绝对模式。

### 4.2 键盘完整复刻与特权组合键
- 统一提取底层**物理扫描码（ScanCode → USB HID Usage ID）**传输，彻底隔离中英文输入法冲突与游戏 `WASD` 误触。
- 全屏控屏时通过低级钩子 `SetWindowsHookExW(WH_KEYBOARD_LL)` 截获 `Win`、`Alt+Tab`、`Win+D` 直接透传至被控端。
- `Ctrl+Alt+Del` 经专用安全通道指令由 `RemoteService.exe` 调用 `SendSAS(FALSE)` 触发。

### 4.3 零驱动起步 → 四大按需虚拟设备驱动演进

| 阶段 | 外设类型 | 实现机制 | 解决的核心痛点 |
| :--- | :--- | :--- | :--- |
| **一期（零驱动）** | 标准键鼠 | 高权限 `SendInput` + `SendSAS` | 零内核驱动、零安装门槛，覆盖 99% 办公、系统设置、UAC、锁屏与常规游戏 |
| **二期（按需驱动）** | **虚拟显示器（IddCx）** | 微软 Indirect Display Driver 框架 | 关物理屏不黑屏、超级屏高分高刷、手机/平板无线副屏 |
| **二期（按需驱动）** | **虚拟声卡（WaveRT/WDM）** | 虚拟播放与录音端点 | 被控端物理静音同时远端听声 + 主控端麦克风直连 |
| **三期（按需驱动）** | **虚拟键鼠（vmulti/VHidMini）** | 独立虚拟 HID 键鼠驱动（需 EV/WHQL 签名） | 突破部分强反作弊程序屏蔽 `LLMHF_INJECTED` 软注入的限制 |
| **三期（按需驱动）** | **虚拟手柄（ViGEmBus）** | 主控端 `XInput` 采集 + 被控端 `ViGEmBus` 注入 | 支持实体手柄与移动端虚拟手柄直连游玩 PC 手柄大作（含震动反馈） |

---

## 5. Qt 6 / C++ 客户端架构与极速渲染

### 5.1 混合 UI 架构权衡（原生控屏 + 可选 WebView2 扩展）

- **核心层与 UI 层零耦合**：`streamer.dll` 为纯 C++20 引擎（零 Qt 依赖），确保未来 Android（NDK）、iOS（ObjC++/Swift）、macOS、TV 端 100% 复用底层串流与传输核心。
- **高频路径旁路 Qt 事件循环**：音视频解码帧与高频 1000 Hz 鼠标位移**严禁走 Qt 跨线程 Signal/Slot**，全部使用**无锁 SPSC RingBuffer + 原生回调**直通渲染线程与网络发送线程。
- **UI 选型建议**：
  - **串流窗口、设备卡片、设置面板、文件管理器、安全悬浮条**：纯原生 **Qt 6**（推荐 **Qt Quick / QML + `QQuickRhiItem`** 实现丝滑暗黑系动效，或 **Qt Widgets + 原生 D3D11/D2D1 窗口**追求极致轻量化）。
  - **可选 WebView2 混合桥接（按需引入）**：对于帮助中心、更新公告、消息中心、用户反馈等高频迭代运营页，可嵌入轻量 WebView2 并定义统一 `JSBridge`（暴露设备状态、剪贴板、主题参数与多端环境标识），实现一套 H5 跨 Win/Mac/iOS/Android 热更新。

### 5.2 Qt 6 RHI / D3D11 零拷贝硬解渲染
- 解码端采用 FFmpeg（LGPL 编译）开启硬件解码：`D3D11VA`（Windows）/ `VideoToolbox`（macOS）/ `VAAPI`（Linux）/ `MediaCodec`（Android）。
- **窗口融合模式**：利用 Qt 6 `QQuickRhiItem` 共享 `ID3D11Device`，直接将硬解输出的 `ID3D11Texture2D`（`NV12`/`P010`）绑定为 `QRhiTexture` 双平面资源，经自定义 Fragment Shader 完成 BT.709/BT.2020 YUV→RGB 转换及锐化后直接与 QML 半透明悬浮控制条合批渲染。
- **全屏电竞模式**：可选独立 `HWND` + `IDXGISwapChain3`（`DXGI_SWAP_EFFECT_FLIP_DISCARD` + `ALLOW_TEARING`），绕过 DWM 桌面合成器额外 1 帧缓冲，极致压低渲染延迟。

---

## 6. 网络传输、内网穿透与弱网对抗架构

### 6.1 传输内核三条工业级路线对比

| 维度 | 路线 A：深度定制 `libwebrtc`（工业界主流推荐） | 路线 B：`MsQuic`（Datagram + Stream） | 路线 C：纯自研 UDP + FEC/NACK |
| :--- | :--- | :--- | :--- |
| **实战成熟度** | **最高**（网易UU远程、Parsec 早期/众多商用云游戏验证） | 高（微软维护，QUIC/HTTP3 成熟） | 需团队长期弱网实测打磨 |
| **开箱能力** | 完整 ICE/STUN/TURN 打洞、DTLS-SRTP 加密、GCC 拥塞控制、Opus FEC/DTX、多路 DataChannel | 原生 TLS 1.3、无队头阻塞多流（极利好文件传输）、Unreliable Datagram | 仅拥有极简包头与完全可控逻辑 |
| **核心改造点** | **必须替换默认编码器/解码器链路为原生零拷贝 NVENC/AMF/QSV/D3D11VA**；解除默认码率上限（放开至 50–500 Mbps）；缩减默认 Jitter Buffer 至游戏低延迟模式 | 需自行集成 ICE 打洞（如 `libnice`/`libjuice`）、视频 FEC 与实时码率拥塞控制 | 所有抗丢包、打洞、拥塞控制与加密握手全自研 |
| **综合推荐度** | **强烈推荐（研发效率与公网弱网稳健度平衡最优）** | 适合高度重视大文件传输且愿自研视频层团队 | 适合拥有专职 RTC 算法专家的大型团队 |

> [!TIP]
> **采用定制 `libwebrtc` 时的关键调优清单**：
> 1. 保留 `PeerConnection` 的 ICE 候选收集、STUN/TURN、DTLS-SRTP、DataChannel 与 Opus 音频引擎。
> 2. 注入自定义 `ExternalVideoEncoderFactory` / `ExternalVideoDecoderFactory`，让 DXGI → NVENC/AMF/QSV 零拷贝帧直通 RTP 打包，同时支持自定义码率上限、YUV 4:4:4 与 10-bit HDR 扩展头。
> 3. 开启 `playout-delay = 0` RTP 扩展，关闭多余解码缓存队列，实现游戏级低延迟。
> 4. 支持链路状态监控与 **P2P ⇄ 中继热切换（`relay_switching`）**：首帧优先快速连通，后台探测直连成功后无感热切，公网突发断流时秒级切中继保活。

### 6.2 信令、NAT 穿透与加密握手时序

```mermaid
sequenceDiagram
    participant C as 主控端 (Qt Client)
    participant S as 信令服务 (Signaling)
    participant STUN as STUN 探测节点
    participant R as 中继节点 (Relay/TURN)
    participant H as Windows 被控端

    H->>S: WSS 长连接注册 (DeviceID + 公钥 + FeatureFlags)
    C->>S: 发起连接 (Target DeviceID + AuthToken + FeatureFlags)
    S->>H: 推送连接请求 (主控设备名/IP属地/能力交集)
    Note over H: 被控端强提醒弹窗/托盘通知 + 权限校验

    par 并发收集 ICE 候选地址 (LAN + IPv6 + IPv4 srflx + Relay)
        C->>STUN: 探测公网映射地址
        H->>STUN: 探测公网映射地址
    end

    C<-->S: 交换 SDP / ICE Candidates
    H<-->S: 交换 SDP / ICE Candidates

    par 并发穿透竞速 (Happy Eyeballs)
        C<-->H: 局域网 / IPv6 直连探测
        C<-->H: IPv4 UDP 打洞 (含端口预测)
        C<-->R: 备用中继链路预热
    end

    Note over C,H: 选定最低 RTT 通道 (LAN/IPv6 > P2P > Relay)
    C<-->H: DTLS-SRTP / Noise_XX 端到端密钥协商 (PFS)
    H==>>C: 加密视音频流 + 多优先级 DataChannel 建立
```

### 6.3 逻辑通道 QoS 优先级划分

| 通道 | 承载数据 | 优先级 | 传输策略 |
| :--- | :--- | :---: | :--- |
| **Ch0** | 键鼠输入、热键、切屏、心跳 | **P0 最高** | 有序可靠（或冗余双发），零丢包、绝对不排队 |
| **Ch1** | 实时视频流（H.265/AV1/H.264） | **P1 高** | 半可靠 + 动态 **FEC（Reed-Solomon/FlexFEC）** + 短窗 NACK + 超时发 PLI/Intra-Refresh，绝不阻塞新帧 |
| **Ch2** | 双向音频流（Opus） | **P1 高** | 不可靠低延迟 + Opus 带内 FEC + 丢包隐藏 PLC |
| **Ch3** | 文件传输 / 剪贴板 / ConPTY 终端 | **P3 后台** | 可靠传输 + **操控优先退让机制**（监测到高帧画面拥塞或键鼠活跃时自动压低文件传输速率） |

---

## 7. 办公辅助与运维扩展设计（二期重点，一期预留通道）

### 7.1 高速双向文件传输（拖拽 + 目录浏览 + 断点续传）
- **交互形态**：
  - **主控 → 被控**：从主控本地直接拖放文件至远程桌面窗口，落点即投递至对应文件夹或默认目录。
  - **被控 → 主控**：在被控桌面拖拽文件时，屏幕边缘自动浮出“拖拽到此处发送给主控端”浮窗，释放即反向极速回传。
  - **双栏文件管理器**：支持递归目录浏览、批量传输、队列暂停/断点续传与 **XXH3 / BLAKE3** 完整性校验。
- **底层性能**：独立可靠流分块并发（256 KB–1 MB Chunk），局域网跑满千兆网卡，公网走 P2P 直传；路径严格校验防目录穿越。

### 7.2 远程电源管理与局域网唤醒（WOL）
- **远程锁屏 / 注销 / 重启 / 关机**：经二次鉴权后由 `RemoteService.exe` 调用 `LockWorkStation` / `InitiateSystemShutdownExW`。触发重启后主控端自动进入“等待系统重启恢复”状态，被控端服务开机重连信令后自动无缝拉回登录锁屏界面。
- **关机唤醒（Wake-on-LAN）**：通过云端查询目标主机绑定的网卡 MAC 与同局域网在线协助节点（`/device/wake_on_lan/info` 思路），由局域网内其他在线设备代发 UDP Magic Packet 唤醒；客户端内置 WOL 环境检测（网卡 BIOS 设置、Windows 快速启动冲突提醒）。

### 7.3 轻量级远程终端（ConPTY 伪终端）
- 基于 Windows 10 1809+ 原生 **ConPTY（`CreatePseudoConsole` / `ResizePseudoConsole`）**，通过按需拉起的 `conpty_bridge.exe` 跨会话执行 PowerShell / CMD，经由加密 DataChannel 双向透传 ANSI 终端流。
- 无需开启高清桌面串流，仅需几十 KB/s 带宽即可完成脚本部署、服务重启、磁盘清理等运维工作，在极差移动网络下也能稳定救火。

---

## 8. 端到端隐私安全与二进制工程加固

### 8.1 全程端到端加密与零知识中继
- **信令面**：全链路 **TLS 1.3** + 客户端证书钉扎（Certificate Pinning），防范公网中间人劫持。
- **媒体与数据面**：采用 **DTLS-SRTP**（libwebrtc 路线）或 **Noise_XX（X25519 + Ed25519 + AES-256-GCM / ChaCha20-Poly1305）**，具备**完美前向保密（PFS）**与防重放滑动窗口；即便经由中继节点转发，服务端也只能路由密文包头，**绝对无法解密画面、键鼠或文件**。

### 8.2 可见性提醒、锁定与增强型隐私屏保
1. **不可隐藏的连接强提醒**：任何远程接入瞬间，被控端弹出系统通知并在桌面边缘展示常驻悬浮安全条（显示主控端名称、IP 属地、连接时长、一键断开、一键暂停操控），操作写入本地加密审计日志。
2. **会话结束与防篡改锁定**：
   - **断开自动锁屏（`disconnect_lock`）**：远控断开瞬间自动锁定被控端 Windows 桌面，防止无人值守电脑暴露在已解锁状态。
   - **客户端防修改锁定（`device_lock`）**：锁定本地客户端设置项，防止他人私自修改访问密码或关闭安全提醒。
3. **增强型隐私屏保（`screen_privacy_enhanced`）**：
   - 物理屏幕可设为纯黑屏或**自定义隐私屏保壁纸**（如限制 1920×1080、≤ 2 MB 的 JPG/PNG，外观伪装为普通屏保更自然），远端照常清晰操控；配合 IddCx 虚拟屏或 `WDA_EXCLUDEFROMCAPTURE` 方案实现。
   - 始终保留物理机本地紧急热键（如 `Ctrl+Alt+Del`）一键强退隐私屏并断连。

### 8.3 二进制安全加固与构建卫生（CI/CD 强制门禁）

| 加固项 | MSVC / CMake 配置 | 防护目的 |
| :--- | :--- | :--- |
| **ASLR + HighEntropyVA + DEP** | `/DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT` | 防范内存破坏与代码注入利用 |
| **完整控制流防护（CFG）** | 编译 `/guard:cf` + 链接 `/GUARD:CF` | 务必同时开启编译与链接标志，防止仅插桩而 `guard_cf` 未生效 |
| **PDB 路径脱敏（必做！）** | 链接器强制 `/PDBALTPATH:%_PDB%` + `/Brepro` | **严禁在发布版 PE 调试目录中暴露 CI 服务器源码绝对路径**；完整 PDB 单独上传内部 Crashpad/Sentry 符号服务器 |
| **代码签名与载荷校验** | Authenticode EV 签名 + `WinVerifyTrust` 校验 | 防止动态库劫持（DLL Hijacking）与驱动载荷被篡改；内核驱动经微软 HLK/Attestation 签名 |

---

## 9. C++20 / Qt 6 工程目录规范与核心接口

### 9.1 推荐 Monorepo 目录结构（CMake + Ninja + vcpkg）

```text
RemoteDeck/
├── CMakeLists.txt                   # 顶层 CMake (C++20, MSVC /guard:cf, /PDBALTPATH:%_PDB%)
├── vcpkg.json                       # 依赖清单 (qt6, openssl/libsodium, opus, protobuf, spdlog)
├── protocol/                        # 跨端通信契约
│   ├── signaling.proto              # 设备注册、鉴权、FeatureFlags、ICE 候选交换
│   ├── control.proto                # 键鼠、多屏、剪贴板、文件、电源、ConPTY 指令
│   └── media_header.h               # 媒体扩展头 (HDR元信息、4:4:4标志、端到端时间戳)
├── core/                            # 纯 C++20 跨平台引擎 -> 编译产出 streamer.dll (零 Qt 依赖!)
│   ├── api/                         # ExchangeControllerInterface / ExchangeControlledInterface
│   ├── transport/                   # 定制 libwebrtc 适配层 (ICE/DTLS-SRTP/DataChannel/Relay热切)
│   ├── codec/                       # NVENC / AMF / QSV / FFmpeg D3D11VA / OpenH264 / Opus
│   ├── file_transfer/               # 双向分块并发、断点续传、XXH3 校验、操控退让限流
│   └── diagnostics/                 # 端到端分段耗时统计与卡顿归因引擎 (delay_reason)
├── host_windows/                    # Windows 被控端多进程组件
│   ├── service/                     # RemoteService.exe (Session 0 SYSTEM 服务 / SendSAS / 电源)
│   ├── healthd/                     # RemoteHealthd.exe (会话监控与进程保活)
│   ├── host_app/                    # RemoteHost.exe (DXGI Output6->5->1 / WGC / WASAPI / 输入注入)
│   ├── codec_detector/              # CodecDetector.exe (独立防崩溃硬件能力探测与缓存生成)
│   ├── conpty_bridge/               # conpty_bridge.exe (跨会话伪终端桥)
│   ├── driver_helper/               # DriverHelper.exe (按需静默驱动安装与签名校验)
│   └── drivers/                     # (二期/三期) IddCx虚拟屏 / 虚拟声卡 / 虚拟输入 / ViGEm
├── client_qt/                       # Qt 6 桌面端应用 (主控端 + 被控设置/提醒 UI)
│   ├── main.cpp
│   ├── renderer_ipc/                # renderer_ipc.dll (独立渲染与输入 IPC 解耦库)
│   ├── render/                      # QQuickRhiItem (D3D11VA/Metal 零拷贝) + 全屏 SwapChain 模式
│   ├── input/                       # Raw Input 捕获、低级键盘钩子、智能鼠标状态机
│   ├── webview_bridge/              # (可选) WebView2 运营/帮助/反馈 H5 统一桥接
│   └── qml/                         # 暗黑现代 UI (设备列表、控屏悬浮胶囊条、隐私屏保设置)
└── server/                          # 云端后端服务 (推荐 Go 高并发架构)
    ├── signaling/                   # WebSocket 信令、在线状态与能力开关下发
    ├── stun_relay/                  # STUN 探测与多线零知识 Relay/TURN 转发节点
    └── api/                         # 账号、设备绑定、WOL 信息、崩溃符号与版本发布
```

### 9.2 核心引擎双向抽象接口示例（`streamer.dll` 边界）

```cpp
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>
#include <functional>

namespace remotedeck {

struct DisplayInfo {
    uint32_t id = 0;
    std::string device_name;
    int32_t x = 0, y = 0;          // 虚拟桌面偏移坐标（兼容负坐标副屏）
    uint32_t width = 0, height = 0;
    uint32_t refresh_hz = 60;
    float dpi_scale = 1.0f;
    bool is_primary = false;
    bool hdr_capable = false;
};

struct CodecCapability {
    std::string gpu_name;
    std::string impl;              // "nvenc" | "amf" | "qsv" | "openh264"
    bool h264 = true;
    bool h265 = false;
    bool av1 = false;
    bool yuv444 = false;
    bool bit10_hdr = false;
    uint32_t max_width = 3840;
    uint32_t max_height = 2160;
};

struct StreamConfig {
    enum class Codec { H264, H265, AV1 } codec = Codec::H265;
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t fps = 60;
    uint32_t target_bitrate_kbps = 12000;
    uint32_t max_bitrate_kbps = 30000;
    bool yuv444 = false;
    bool hdr10 = false;
};

struct InputEvent {
    enum class Type : uint8_t { MouseAbs, MouseRel, MouseBtn, MouseWheel, KeyHid } type;
    uint64_t timestamp_us = 0;
    int32_t x = 0, y = 0;
    uint32_t code = 0;             // 按钮掩码 或 USB HID Usage ID
    bool pressed = false;
};

struct DelayStats {
    float capture_ms = 0.0f;
    float encode_ms = 0.0f;
    float network_rtt_ms = 0.0f;
    float decode_ms = 0.0f;
    float render_ms = 0.0f;
    float packet_loss_pct = 0.0f;
    uint32_t current_fps = 0;
    uint32_t current_bitrate_kbps = 0;
    std::string bottleneck_hint;   // "none" | "network_high_rtt" | "host_gpu_busy" | "client_decode_slow"
};

// 被控端引擎接口（由 streamer.dll 导出，供 RemoteHost.exe 调用）
class IControlledEngine {
public:
    virtual ~IControlledEngine() = default;
    virtual bool StartSession(const std::string& session_json) = 0;
    virtual void StopSession() = 0;
    virtual std::vector<DisplayInfo> GetDisplays() = 0;
    virtual bool SwitchDisplay(uint32_t display_id) = 0;
    virtual bool ReconfigureStream(const StreamConfig& cfg) = 0;
};

// 主控端引擎接口（由 streamer.dll 导出，供 RemoteClient.exe 调用）
class IControllerEngine {
public:
    virtual ~IControllerEngine() = default;
    virtual bool Connect(const std::string& session_json) = 0;
    virtual void Disconnect() = 0;
    virtual void SendInput(const InputEvent& ev) = 0;
    virtual void RequestDisplaySwitch(uint32_t display_id) = 0;
    virtual void RequestStreamConfig(const StreamConfig& cfg) = 0;
    virtual DelayStats GetRealtimeStats() const = 0;
};

} // namespace remotedeck
```

---

## 10. 商用合规依赖清单

> [!WARNING]
> **商业/闭源发布协议红线**：切勿在未评估法务风险前静态链接 GPL 组件（如 `x264/x265`、带 `--enable-gpl` 的 FFmpeg）或静态链接 LGPL 版 Qt。下表均按商用友好许可筛选：

| 功能模块 | 推荐组件 | 开源协议 | 合规落地要点 |
| :--- | :--- | :--- | :--- |
| **桌面 UI** | **Qt 6.8 LTS（动态链接）** | LGPL-3.0 | 动态链接 Qt DLL、保留版权声明与用户替换库说明（商业全静态打包需购买 Qt 商业授权） |
| **传输与弱网引擎** | **libwebrtc（定制分支）** 或 **MsQuic** | BSD-3-Clause / MIT | 完整支持商用闭源；若采用 libwebrtc 需移除内部非商用专利软编，统一走系统/GPU 硬件编码 |
| **硬件编码 SDK** | NVIDIA NVENC / AMD AMF / Intel oneVPL | 厂商商用许可 / MIT | 直接调用用户显卡驱动硬编能力，零拷贝最低延迟 |
| **解码与软编兜底** | **FFmpeg（纯 LGPL 编译）** + **OpenH264** | LGPL-2.1 / BSD | 编译 FFmpeg 严格禁用 `--enable-gpl` 与 `--enable-nonfree` |
| **音频编码** | **libopus** | BSD-3-Clause | 零专利费、顶级低延迟抗丢包表现 |
| **崩溃收集与远程终端** | **Crashpad** + **Windows ConPTY** | Apache-2.0 / OS 原生 | 轻量独立崩溃转储；ConPTY 直接调用系统 API（兼容旧 Win10 可附带开源 `OpenConsole`） |
| **云端信令与中继** | **Go（WebSocket + 高性能 UDP 转发）** | BSD / MIT | 开发迭代快、协程并发高、单机中继转发成本极低 |

---

## 11. 分阶段开发路线图（Roadmap）

```mermaid
flowchart LR
    M1["M1: 局域网核心闭环\n(第 1-4 周)\nDXGI+NVENC/AMF/QSV\nCodecDetector防驱崩\nQt6 RHI硬解+键鼠+多屏"] --> M2["M2: 公网穿透与安全 MVP\n(第 5-8 周)\n定制libwebrtc打洞+中继热切\nSession 0服务+Healthd\nE2EE+提醒+音频+诊断"]
    M2 --> M3["M3: 办公与隐私商用版\n(第 9-14 周)\n双向拖拽文件+剪贴板\n远程开关机/WOL+ConPTY\n增强隐私屏+IddCx虚拟屏"]
    M3 --> M4["M4: 多端互通与游戏生态\n(第 15-20 周+)\nAndroid/iOS/TV端复用核心\nViGEm手柄+虚拟输入/声卡\n144fps HDR+无线副屏"]
```

| 里程碑 | 周期 | 核心交付物 | 关键验收标准（DoD） |
| :--- | :--- | :--- | :--- |
| **M1：局域网极速原型** | 第 1–4 周 | `CodecDetector.exe`、Windows DXGI (`Output6→1`) + NVENC/AMF/QSV 硬编 + MMCSS 调度、Qt 6 RHI 硬解渲染、绝对/相对键鼠、多屏热切换 | 局域网 1080p60 端到端延迟 < 15 ms；故障驱动探测不闪退；动态改码率/帧率与切屏无黑屏断连 |
| **M2：公网穿透与安全 MVP** | 第 5–8 周 | 信令/STUN/Relay 服务、定制 `libwebrtc`（DTLS-SRTP + P2P/Relay 热切换 + Feature Flag 协商）、`RemoteService` + `RemoteHealthd`、WASAPI+Opus、连接强提醒与 `delay_reason` OSD | 设备码/账号 2 秒内跨公网建连；10% 丢包可流畅操控；锁屏与 UAC 弹窗完全可控；PDB 脱敏与 CFG 体检全通过 |
| **M3：办公与隐私商用版（v1.0）** | 第 9–14 周 | 双向拖拽文件传输 + 断点续传、智能剪贴板、远程关机/重启无缝回连/WOL、`conpty_bridge` 远程终端、增强型隐私屏保与断开自动锁屏、`IddCx` 虚拟屏与超级屏、`DriverHelper` 按需装驱、macOS 主控端 | 局域网文件传输 ≥ 80 MB/s 且不卡屏；关物理屏仍可高刷远控；通过 72 小时无人值守稳定性压测 |
| **M4：多端互通与游戏进阶（v2.0）** | 第 15–20 周+ | 复用 `streamer.dll` 推出 Android / iOS / Android TV 客户端、虚拟声卡（远端静音+麦直连）、`ViGEmBus` 手柄与虚拟 HID 输入、144fps + HDR10 + 无线副屏 | 手机/平板/TV 跨端畅连；支持自定义触控键位与手柄直连游玩 PC 游戏 |

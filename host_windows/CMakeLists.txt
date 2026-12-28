# 1. Isolated crash-safe GPU & hardware codec detector
add_executable(CodecDetector
    codec_detector/main.cpp
)
target_link_libraries(CodecDetector
    PRIVATE
        dxgi
        d3d11
        mfplat
        mfuuid
        ole32
)

# 2. High-performance Windows user-session host (DXGI + D3D11 NV12 + MF HW Encoder + WASAPI + Privacy + WOL + Input)
add_executable(RemoteHost
    host_app/main.cpp
    host_app/dxgi_capturer.cpp
    host_app/d3d11_csc.cpp
    host_app/mf_hw_encoder.cpp
    host_app/input_injector_win32.cpp
    host_app/lan_beacon.cpp
    host_app/audio_wasapi.cpp
    host_app/privacy_screen.cpp
    host_app/power_wol.cpp
    host_app/window_manager.cpp
    host_app/host_audio_mute.cpp
    host_app/clipboard_sync.cpp
)
target_link_libraries(RemoteHost
    PRIVATE
        RemoteDeck::Streamer
        dxgi
        d3d11
        dwmapi
        mfplat
        mfuuid
        avrt
        user32
        gdi32
        ole32
        shcore
        ws2_32
        advapi32
)

# 3. Session 0 SYSTEM Windows Service (unattended startup, UAC/Winlogon spawn, SendSAS, power control)
add_executable(RemoteService
    service/main.cpp
)
target_link_libraries(RemoteService
    PRIVATE
        advapi32
        wtsapi32
        userenv
)

# 4. Lightweight remote terminal bridge (Windows ConPTY)
add_executable(conpty_bridge
    conpty_bridge/main.cpp
)

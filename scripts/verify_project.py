#!/usr/bin/env python3
"""Automated static & structural verification for RemoteDeck Monorepo."""

import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

REQUIRED_FILES = [
    "README.md",
    "CMakeLists.txt",
    "CMakePresets.json",
    ".gitignore",
    "docs/uu_remote_architecture_design.md",
    "docs/server_minimal_deployment_guide.md",
    "server/.env.example",
    "server/Caddyfile",
    "server/turnserver.conf",
    "server/docker-compose.yml",
    "server/scripts/init_server.sh",
    "server/signaling/go.mod",
    "server/signaling/Dockerfile",
    "server/signaling/main.go",
    "server/signaling/main_test.go",
    "protocol/CMakeLists.txt",
    "protocol/signaling.proto",
    "protocol/control.proto",
    "protocol/include/remotedeck/protocol/wire_types.h",
    "core/CMakeLists.txt",
    "core/include/remotedeck/core/interfaces.h",
    "core/include/remotedeck/core/spsc_ring_buffer.h",
    "core/include/remotedeck/core/feature_flags.h",
    "core/src/feature_flags.cpp",
    "core/include/remotedeck/core/delay_diagnostics.h",
    "core/src/delay_diagnostics.cpp",
    "core/include/remotedeck/core/file_transfer.h",
    "core/src/file_transfer.cpp",
    "core/include/remotedeck/core/streamer_exports.h",
    "core/src/streamer_exports.cpp",
    "core/include/remotedeck/core/lan_transport.h",
    "core/src/lan_transport.cpp",
    "core/include/remotedeck/core/webrtc_transport.h",
    "core/src/webrtc_transport.cpp",
    "host_windows/CMakeLists.txt",
    "host_windows/codec_detector/main.cpp",
    "host_windows/host_app/mmcss_guard.h",
    "host_windows/host_app/dxgi_capturer.h",
    "host_windows/host_app/dxgi_capturer.cpp",
    "host_windows/host_app/d3d11_csc.h",
    "host_windows/host_app/d3d11_csc.cpp",
    "host_windows/host_app/mf_hw_encoder.h",
    "host_windows/host_app/mf_hw_encoder.cpp",
    "host_windows/host_app/input_injector_win32.h",
    "host_windows/host_app/input_injector_win32.cpp",
    "host_windows/host_app/lan_beacon.h",
    "host_windows/host_app/lan_beacon.cpp",
    "host_windows/host_app/audio_wasapi.h",
    "host_windows/host_app/audio_wasapi.cpp",
    "host_windows/host_app/privacy_screen.h",
    "host_windows/host_app/privacy_screen.cpp",
    "host_windows/host_app/power_wol.h",
    "host_windows/host_app/power_wol.cpp",
    "host_windows/host_app/main.cpp",
    "host_windows/service/main.cpp",
    "host_windows/conpty_bridge/main.cpp",
    "client_qt/CMakeLists.txt",
    "client_qt/shaders/video.vert",
    "client_qt/shaders/video.frag",
    "client_qt/src/main.cpp",
    "client_qt/src/video_rhi_item.h",
    "client_qt/src/video_rhi_item.cpp",
    "client_qt/src/mf_hw_decoder.h",
    "client_qt/src/mf_hw_decoder.cpp",
    "client_qt/src/lan_discovery.h",
    "client_qt/src/lan_discovery.cpp",
    "client_qt/src/signaling_client.h",
    "client_qt/src/signaling_client.cpp",
    "client_qt/src/raw_input_filter.h",
    "client_qt/src/raw_input_filter.cpp",
    "client_qt/src/remote_controller_vm.h",
    "client_qt/src/remote_controller_vm.cpp",
    "client_qt/qml/Main.qml",
    "scripts/setup_windows_dev.ps1",
]


def check_balanced_braces(path: pathlib.Path) -> tuple[bool, str]:
    text = path.read_text(encoding="utf-8")
    depth = 0
    i = 0
    n = len(text)
    in_line_comment = False
    in_block_comment = False
    in_str = None  # '"', "'", or '`'

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""

        if in_line_comment:
            if ch == "\n":
                in_line_comment = False
            i += 1
            continue
        if in_block_comment:
            if ch == "*" and nxt == "/":
                in_block_comment = False
                i += 2
                continue
            i += 1
            continue
        if in_str is not None:
            if in_str != "`" and ch == "\\":
                i += 2
                continue
            if ch == in_str:
                in_str = None
            i += 1
            continue

        if ch == "/" and nxt == "/":
            in_line_comment = True
            i += 2
            continue
        if ch == "/" and nxt == "*":
            in_block_comment = True
            i += 2
            continue
        if ch in ('"', "'", "`"):
            in_str = ch
            i += 1
            continue

        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth < 0:
                return False, "unexpected closing brace '}'"
        i += 1

    return (depth == 0, f"unclosed braces: depth={depth}")


def main() -> int:
    errors: list[str] = []

    # 1. File presence & non-empty check
    for rel in REQUIRED_FILES:
        p = ROOT / rel
        if not p.is_file() or p.stat().st_size == 0:
            errors.append(f"Missing or empty file: {rel}")

    # 2. JSON syntax validation
    try:
        presets = json.loads((ROOT / "CMakePresets.json").read_text(encoding="utf-8"))
        assert len(presets.get("configurePresets", [])) >= 2
    except Exception as exc:
        errors.append(f"Invalid CMakePresets.json: {exc}")

    # 3. Hardening flags audit in top-level CMakeLists.txt
    cmake_root = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    for flag in ["/guard:cf", "/GUARD:CF", "/DYNAMICBASE", "/HIGHENTROPYVA", "/NXCOMPAT", "/PDBALTPATH:%_PDB%"]:
        if flag not in cmake_root:
            errors.append(f"Missing MSVC hardening flag in CMakeLists.txt: {flag}")

    # 4. coturn security & cost guardrails audit
    turn_conf = (ROOT / "server/turnserver.conf").read_text(encoding="utf-8")
    for directive in ["use-auth-secret", "denied-peer-ip=169.254.0.0-169.254.255.255", "max-bps=", "no-cli"]:
        if directive not in turn_conf:
            errors.append(f"Missing coturn security/cost directive: {directive}")

    compose = (ROOT / "server/docker-compose.yml").read_text(encoding="utf-8")
    if "network_mode: host" not in compose or "--external-ip=" not in compose:
        errors.append("docker-compose.yml missing host-network or external-ip mapping for coturn")

    # 5. Brace balance sanity across all Go, C++, QML, and Proto files
    code_exts = {".go", ".h", ".cpp", ".qml", ".proto", ".vert", ".frag"}
    checked_code = 0
    for rel in REQUIRED_FILES:
        p = ROOT / rel
        if p.suffix in code_exts and p.is_file():
            ok, msg = check_balanced_braces(p)
            checked_code += 1
            if not ok:
                errors.append(f"Syntax/brace mismatch in {rel}: {msg}")

    if errors:
        print(f"[FAIL] Found {len(errors)} issue(s):")
        for e in errors:
            print(f"  - {e}")
        return 1

    print(f"[PASS] Verified {len(REQUIRED_FILES)} files ({checked_code} source/protocol files), CMake hardening, JSON presets, and coturn/Docker security guardrails.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

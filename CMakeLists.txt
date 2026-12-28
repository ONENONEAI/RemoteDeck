cmake_minimum_required(VERSION 3.24)

project(RemoteDeck
    VERSION 0.1.0
    DESCRIPTION "Cross-platform ultra-low-latency remote desktop control tool"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Unified output directories
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

option(REMOTEDECK_BUILD_HOST_WINDOWS "Build Windows host components (DXGI/MF/CodecDetector/Service)" ON)
option(REMOTEDECK_BUILD_QT_CLIENT "Build Qt 6 QML + RHI desktop client if Qt6 is found" ON)
option(REMOTEDECK_WITH_LIBWEBRTC "Enable custom libwebrtc transport backend" OFF)
option(REMOTEDECK_ENABLE_HARDENING "Enable MSVC CFG, ASLR/DEP, and PDB path sanitization" ON)

# Global security hardening and build hygiene (V2.0 specification Section 8.3)
if(MSVC AND REMOTEDECK_ENABLE_HARDENING)
    add_compile_definitions(
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        _CRT_SECURE_NO_WARNINGS
    )
    add_compile_options(
        /utf-8
        /W4
        /wd4251
        /permissive-
        /guard:cf            # Control Flow Guard instrumentation
        /sdl                 # Additional security checks
        /Qspectre-           # Explicitly controlled; enable /Qspectre if Spectre libs installed
    )
    add_link_options(
        /GUARD:CF            # Enforce CFG flag in PE Load Config
        /DYNAMICBASE         # ASLR
        /HIGHENTROPYVA       # 64-bit High Entropy ASLR
        /NXCOMPAT            # DEP
        /PDBALTPATH:%_PDB%   # Sanitize absolute CI/local build path from PE debug directory
    )
endif()

add_subdirectory(protocol)
add_subdirectory(core)

if(WIN32 AND REMOTEDECK_BUILD_HOST_WINDOWS)
    add_subdirectory(host_windows)
endif()

if(REMOTEDECK_BUILD_QT_CLIENT)
    find_package(Qt6 6.7 QUIET COMPONENTS Core Gui Quick QuickControls2 Network WebSockets ShaderTools)
    if(Qt6_FOUND)
        message(STATUS "[RemoteDeck] Found Qt6 ${Qt6_VERSION} -> building client_qt")
        add_subdirectory(client_qt)
    else()
        message(WARNING "[RemoteDeck] Qt6 (>= 6.7) not found. Skipping client_qt. Set CMAKE_PREFIX_PATH to your Qt6 MSVC path or run scripts/setup_windows_dev.ps1.")
    endif()
endif()

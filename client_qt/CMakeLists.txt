qt_standard_project_setup(REQUIRES 6.7)
qt_policy(SET QTP0004 NEW)

qt_add_executable(RemoteClient
    src/main.cpp
    src/mf_hw_decoder.h
    src/mf_hw_decoder.cpp
    src/lan_discovery.h
    src/lan_discovery.cpp
    src/signaling_client.h
    src/signaling_client.cpp
    src/raw_input_filter.h
    src/raw_input_filter.cpp
    src/remote_controller_vm.h
    src/remote_controller_vm.cpp
)

qt_add_qml_module(RemoteClient
    URI RemoteDeck.UI
    VERSION 1.0
    SOURCES
        src/video_rhi_item.h
        src/video_rhi_item.cpp
    QML_FILES
        qml/Main.qml
)

target_include_directories(RemoteClient
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

# Compile GLSL 440 NV12->RGB shaders into cross-platform .qsb (HLSL/D3D11, Metal, Vulkan)
qt_add_shaders(RemoteClient "video_shaders"
    PREFIX "/qt/qml/RemoteDeck/UI"
    FILES
        shaders/video.vert
        shaders/video.frag
)

target_link_libraries(RemoteClient
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::GuiPrivate
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Network
        Qt6::WebSockets
        RemoteDeck::Streamer
)

if(WIN32)
    target_link_libraries(RemoteClient
        PRIVATE
            user32
            mfplat
            mfuuid
            ole32
    )
    set_target_properties(RemoteClient PROPERTIES WIN32_EXECUTABLE TRUE)
endif()

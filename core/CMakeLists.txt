add_library(streamer SHARED
    src/feature_flags.cpp
    src/delay_diagnostics.cpp
    src/file_transfer.cpp
    src/lan_transport.cpp
    src/webrtc_transport.cpp
    src/streamer_exports.cpp
)
add_library(RemoteDeck::Streamer ALIAS streamer)

target_compile_definitions(streamer
    PRIVATE
        REMOTEDECK_STREAMER_EXPORTS
)

if(REMOTEDECK_WITH_LIBWEBRTC)
    target_compile_definitions(streamer PUBLIC REMOTEDECK_WITH_LIBWEBRTC=1)
endif()

target_include_directories(streamer
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(streamer
    PUBLIC
        RemoteDeck::Protocol
)

if(WIN32)
    target_link_libraries(streamer PRIVATE ws2_32)
endif()

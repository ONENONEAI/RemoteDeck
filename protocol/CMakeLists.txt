add_library(remotedeck_protocol INTERFACE)
add_library(RemoteDeck::Protocol ALIAS remotedeck_protocol)

target_include_directories(remotedeck_protocol
    INTERFACE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

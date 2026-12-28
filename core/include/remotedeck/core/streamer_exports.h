#pragma once

#if defined(_WIN32)
  #if defined(REMOTEDECK_STREAMER_EXPORTS)
    #define REMOTEDECK_API __declspec(dllexport)
  #else
    #define REMOTEDECK_API __declspec(dllimport)
  #endif
#else
  #define REMOTEDECK_API __attribute__((visibility("default")))
#endif

namespace remotedeck {
class IControllerEngine;
class IControlledEngine;
}

extern "C" {
// Dual-role DLL ABI exports allowing both RemoteClient and RemoteHost to load streamer.dll cleanly
REMOTEDECK_API remotedeck::IControllerEngine* ExchangeControllerInterface();
REMOTEDECK_API remotedeck::IControlledEngine* ExchangeControlledInterface();
REMOTEDECK_API const char* RemoteDeckStreamerVersion();
}

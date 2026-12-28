@echo off
cd /d "%~dp0build\windows-msvc-relwithdebinfo\bin"
start "RemoteDeck Host" RemoteHost.exe --lan-port 48900 --fps 60 --bitrate 12000

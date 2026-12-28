@echo off
cd /d "%~dp0build\windows-msvc-relwithdebinfo\bin"
taskkill /F /IM RemoteWebGateway.exe >NUL 2>&1
taskkill /F /IM RemoteHost.exe >NUL 2>&1
taskkill /F /IM conpty_bridge.exe >NUL 2>&1
timeout /t 1 /nobreak >NUL
start "RemoteDeck" /min RemoteWebGateway.exe --spawn-host --open-qr

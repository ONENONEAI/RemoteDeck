@echo off
cd /d "%~dp0build\windows-msvc-relwithdebinfo\bin"
tasklist /FI "IMAGENAME eq RemoteHost.exe" 2>NUL | find /I "RemoteHost.exe" >NUL
if errorlevel 1 (
    start "RemoteDeck Host" /min RemoteHost.exe --lan-port 48900 --fps 60 --bitrate 12000
    timeout /t 1 /nobreak >NUL
)
tasklist /FI "IMAGENAME eq RemoteWebGateway.exe" 2>NUL | find /I "RemoteWebGateway.exe" >NUL
if errorlevel 1 (
    start "RemoteDeck Mobile WebCodecs Gateway" RemoteWebGateway.exe --host-ip 127.0.0.1 --host-port 48900
)
start "" RemoteClient.exe

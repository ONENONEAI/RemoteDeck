# RemoteDeck Windows 一键开发环境配置脚本（优先安装至 E:\tools，避免占用 C 盘）
# 使用方式（管理员 PowerShell）：
#   powershell -ExecutionPolicy Bypass -File scripts\setup_windows_dev.ps1

$ErrorActionPreference = "Stop"
$ToolsRoot = "E:\tools"
New-Item -ItemType Directory -Force -Path $ToolsRoot | Out-Null

Write-Host "=== 1/5 安装 CMake 与 Ninja ===" -ForegroundColor Cyan
winget install -e --id Kitware.CMake --location "$ToolsRoot\CMake" --accept-package-agreements --accept-source-agreements
winget install -e --id Ninja-build.Ninja --accept-package-agreements --accept-source-agreements

Write-Host "=== 2/5 安装 Go 1.23+ (用于信令服务端本地测试与编译) ===" -ForegroundColor Cyan
winget install -e --id GoLang.Go --location "$ToolsRoot\Go" --accept-package-agreements --accept-source-agreements
[Environment]::SetEnvironmentVariable("GOPATH", "$ToolsRoot\gopath", "User")
[Environment]::SetEnvironmentVariable("GOCACHE", "$ToolsRoot\gocache", "User")

Write-Host "=== 3/5 安装 Visual Studio 2022 C++ Build Tools (MSVC + Windows SDK 至 E 盘) ===" -ForegroundColor Cyan
winget install -e --id Microsoft.VisualStudio.2022.BuildTools `
  --override "--quiet --wait --norestart --installPath $ToolsRoot\VS2022BuildTools --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended" `
  --accept-package-agreements --accept-source-agreements

Write-Host "=== 4/5 使用 aqtinstall 免登录安装 Qt 6.8.1 (MSVC 2022 x64 + ShaderTools + WebSockets) 至 E:\tools\Qt ===" -ForegroundColor Cyan
python -m pip install --upgrade aqtinstall
python -m aqt install-qt windows desktop 6.8.1 win64_msvc2022_64 -m qtshadertools qtwebsockets -O "$ToolsRoot\Qt"

Write-Host "=== 5/5 完成！请新开 Developer PowerShell 执行以下构建命令 ===" -ForegroundColor Green
Write-Host "  `$env:CMAKE_PREFIX_PATH = '$ToolsRoot\Qt\6.8.1\msvc2022_64'" -ForegroundColor Yellow
Write-Host "  cd '<path-to-RemoteDeck>'" -ForegroundColor Yellow
Write-Host "  cmake --preset windows-msvc-relwithdebinfo" -ForegroundColor Yellow
Write-Host "  cmake --build --preset windows-msvc-relwithdebinfo" -ForegroundColor Yellow

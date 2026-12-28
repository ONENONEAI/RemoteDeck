$ErrorActionPreference = 'Stop'

# Import MSVC x64 environment from vcvars64.bat cleanly into PowerShell
$vcvars = 'E:\tools\VS2022BuildTools\VC\Auxiliary\Build\vcvars64.bat'
$envDump = cmd /c "`"$vcvars`" >nul && set"
foreach ($line in $envDump) {
    if ($line -match '^([^=]+)=(.*)$') {
        [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process')
    }
}

$env:PATH = "E:\tools\cmake\bin;E:\tools\ninja;E:\tools\Qt\6.8.1\msvc2022_64\bin;$env:PATH"
$env:CMAKE_PREFIX_PATH = 'E:\tools\Qt\6.8.1\msvc2022_64'

$realRoot = Split-Path -Parent $PSScriptRoot
# Create an ASCII NTFS junction pointing to the real repo so Qt's qmlimportscanner handles non-ASCII paths cleanly
$asciiLink = 'E:\tools\_rd_src'
if (Test-Path $asciiLink) {
    cmd /c "rmdir `"$asciiLink`"" | Out-Null
}
cmd /c "mklink /J `"$asciiLink`" `"$realRoot`"" | Out-Null

Set-Location $asciiLink

Write-Host "cl: $(Get-Command cl | Select-Object -ExpandProperty Source)"
Write-Host "cmake: $(Get-Command cmake | Select-Object -ExpandProperty Source)"
Write-Host "ninja: $(Get-Command ninja | Select-Object -ExpandProperty Source)"

cmake --preset windows-msvc-relwithdebinfo
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

cmake --build --preset windows-msvc-relwithdebinfo
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$clientExe = Join-Path $asciiLink 'build\windows-msvc-relwithdebinfo\bin\RemoteClient.exe'
if (Test-Path $clientExe) {
    Write-Host "=== Deploying Qt 6 runtime DLLs for RemoteClient.exe ==="
    & 'E:\tools\Qt\6.8.1\msvc2022_64\bin\windeployqt.exe' `
        --qmldir (Join-Path $asciiLink 'client_qt\qml') `
        --no-translations `
        $clientExe
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

Write-Host "=== BUILD SUCCESS (Outputs in $realRoot\build\windows-msvc-relwithdebinfo\bin) ===" -ForegroundColor Green

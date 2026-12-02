param([string]$OutputName = 'Open_SHARC_Tool.exe')
$ErrorActionPreference = 'Stop'

$hostDir = $PSScriptRoot
$distDir = Join-Path $hostDir 'dist'
New-Item -ItemType Directory -Force -Path $distDir | Out-Null

$gcc     = 'C:\mingw64\bin\gcc.exe'
$windres = 'C:\mingw64\bin\windres.exe'
$resObj  = Join-Path $distDir 'app_res.o'

& $windres (Join-Path $hostDir 'app.rc') '-O' 'coff' '-o' $resObj
if ($LASTEXITCODE) { throw 'windres failed' }

& $gcc '-std=c11' '-O2' '-Wall' '-Wextra' '-Wno-unused-parameter' `
    '-static' '-mwindows' `
    '-finput-charset=UTF-8' '-fexec-charset=UTF-8' `
    (Join-Path $hostDir 'sharc_tool.c') $resObj `
    '-o' (Join-Path $distDir $OutputName) `
    '-lsetupapi' '-lhid' '-lwinusb' '-lcomdlg32' '-lcomctl32' '-lgdi32' '-lshell32'
if ($LASTEXITCODE) { throw 'MinGW64 GUI build failed' }

# Also build a console-attached CLI+GUI debug-friendly twin or keep single exe that attaches parent console!
# Note: sharc_tool.c calls AttachConsole(ATTACH_PARENT_PROCESS) when invoked with CLI arguments,
# so a SINGLE Open_SHARC_Tool.exe works silently as a clean GUI app when double-clicked AND
# prints full CLI output when invoked from PowerShell/CMD!
Remove-Item -Force $resObj -ErrorAction SilentlyContinue
Write-Host ("Built: {0} ({1:N0} bytes)" -f (Join-Path $distDir $OutputName), (Get-Item (Join-Path $distDir $OutputName)).Length)

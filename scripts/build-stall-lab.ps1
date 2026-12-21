<#
.SYNOPSIS
Build the fake-only fault lab. Never stage files from these directories.
#>
param([switch]$Isolated)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Visual Studio x64 C++ tools required' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$variant = if ($Isolated) { 'isolated-lab' } else { 'stall-lab' }
$useWorkers = if ($Isolated) { 'ON' } else { 'OFF' }
$build = Join-Path $repo "build\$variant"
$configure = "cmake -S `"$repo\native`" -B `"$build`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DEDGE_BUILD_ZOOM_ENGINE=OFF -DEDGE_STALL_LAB=ON -DEDGE_ISOLATE_LAB=$useWorkers"
cmd /c "`"$vcvars`" >nul && $configure && cmake --build `"$build`" --target corevideo-edge corevideo-zoom-engine-fake"
if ($LASTEXITCODE) { throw 'Stall lab build failed' }

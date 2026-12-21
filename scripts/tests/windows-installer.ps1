# Disposable GitHub-hosted Windows only. Never install a release or use private assets here.
$ErrorActionPreference = 'Stop'
if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or !$env:RUNNER_TEMP) {
  throw 'This synthetic install drill requires a disposable GitHub-hosted runner.'
}
$root = Join-Path $env:RUNNER_TEMP "Installer drill $([Guid]::NewGuid().ToString('N'))"
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$stage = Join-Path $root 'stage'
$registry = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\CoreVideoEdge'
$link = Join-Path ([Environment]::GetFolderPath('Programs')) 'CoreVideo Edge.lnk'
$vcKey = 'HKLM:\Software\Microsoft\VisualStudio\14.0\VC\Runtimes\x64'
if ((Test-Path $registry) -or (Test-Path $link) -or (Get-ItemPropertyValue $vcKey Installed) -ne 1) {
  throw 'Expected a clean Windows image with the VC++ runtime.'
}
. "$repo\scripts\lib\installer-inventory.ps1"
$nsis = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'NSIS\makensis.exe'
$icon = Join-Path $repo 'app\CoreVideoEdge.Desktop\Assets\CoreVideoEdge.ico'
New-Item -ItemType Directory -Path "$stage\test resources" -Force | Out-Null
$bin = Join-Path $repo 'build\bin'
foreach ($exe in 'corevideo-edge.exe','corevideo-edge-iso.exe','corevideo-zoom-engine-fake.exe') {
  Copy-Item -LiteralPath (Join-Path $bin $exe) -Destination $stage
}
# Stand-in for the UI executable. The real signed payload has its own VM gate.
Copy-Item -LiteralPath "$bin\corevideo-edge.exe" -Destination "$stage\CoreVideoEdge.exe"
Set-Content -LiteralPath "$stage\test resources\asset.txt" -Value 'fixture'
Set-Content -LiteralPath "$stage\build-manifest.json" -Value '{}'
New-EdgeRemovalLists $stage $root
function New-Fixture([string]$Name) {
  $setup = Join-Path $root "$Name.exe"
  Set-Content -LiteralPath "$stage\test resources\asset.txt" -Value $Name
  $defines = @("/DRELEASE_ID=$Name", '/DAPP_VERSION=0.0.0', "/DSTAGE_DIR=$stage",
    "/DVCREDIST=$stage\CoreVideoEdge.exe", "/DOUTFILE=$setup", "/DICON=$icon",
    '/DBUILD_LABEL=CI fixture', "/DLOCK_LIST=$root\locks.nsh", "/DREMOVE_LIST=$root\remove.nsh")
  & $nsis /V2 @defines "$repo\scripts\installer\CoreVideoEdge.nsi" | Out-Host
  if ($LASTEXITCODE) { throw 'NSIS compilation failed.' }
  return $setup
}
function Invoke-Fixture([string]$Exe, [string]$Target, [int]$Expected, [switch]$Uninstall) {
  $arg = if ($Uninstall) { "_?=$Target" } else { "/D=$Target" }
  $proc = Start-Process -WindowStyle Hidden -FilePath $Exe -ArgumentList @('/S', $arg) -PassThru
  if (!$proc.WaitForExit(60000) -or $proc.ExitCode -ne $Expected) {
    throw "Unexpected installer result $($proc.ExitCode) for $Exe, expected $Expected"
  }
}
function Assert-Active([string]$Path, [string]$Version) {
  if ((Get-ItemPropertyValue $registry InstallLocation) -ne $Path -or
      (Get-ItemPropertyValue $registry DisplayVersion) -ne $Version -or !(Test-Path $link) -or
      (Get-Content -LiteralPath "$Path\test resources\asset.txt") -ne $Version) { throw 'Registration or inventory mismatch.' }
  $versionLine = & "$Path\corevideo-edge.exe" --version
  if ($LASTEXITCODE -or "$versionLine" -notmatch '^corevideo-edge ') { throw 'Installed node failed.' }
  $state = '{"cmd":"state","id":"ci"}' | & "$Path\corevideo-edge.exe" --fake
  if ($LASTEXITCODE -or ($state -join '') -notmatch '"engineKind"\s*:\s*"fake"') { throw 'Installed fake-engine smoke failed.' }
}
$old = New-Fixture 'older'
$new = New-Fixture 'newer'
$a = Join-Path $root 'previous build'
$b = Join-Path $root 'next build'
$c = Join-Path $root 'rollback build'
Invoke-Fixture $old $a 0
Assert-Active $a 'older'
Invoke-Fixture $new $a 3
$lock = [IO.File]::OpenRead("$a\corevideo-edge-iso.exe")
try { Invoke-Fixture $new $b 2 } finally { $lock.Dispose() }
Assert-Active $a 'older'
Invoke-Fixture $new $b 0
Assert-Active $b 'newer'
Invoke-Fixture "$a\Uninstall.exe" $a 3 -Uninstall
Assert-Active $b 'newer'
$canary = "$b\test resources\recording.keep"
Set-Content -LiteralPath $canary -Value 'retain'
$lock = [IO.File]::OpenRead("$b\test resources\asset.txt")
try { Invoke-Fixture "$b\Uninstall.exe" $b 2 -Uninstall } finally { $lock.Dispose() }
Assert-Active $b 'newer'
Invoke-Fixture "$b\Uninstall.exe" $b 0 -Uninstall
if ((Test-Path $registry) -or (Test-Path $link) -or (Get-Content -LiteralPath $canary) -ne 'retain' -or
    (Test-Path "$b\corevideo-edge.exe") -or (Test-Path "$b\test resources\asset.txt")) { throw 'Unsafe uninstall.' }
Invoke-Fixture $old $c 0
Assert-Active $c 'older'
Invoke-Fixture "$c\Uninstall.exe" $c 0 -Uninstall
if ((Test-Path $registry) -or (Test-Path $link) -or !(Test-Path "$a\corevideo-edge.exe") -or
    (Get-Content -LiteralPath $canary) -ne 'retain') { throw 'Rollback did not preserve prior files.' }
Write-Host 'Synthetic install, lock refusal, upgrade, uninstall, rollback and preservation passed.'

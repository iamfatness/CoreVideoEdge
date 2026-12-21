<#
.SYNOPSIS
  Builds a CoreVideo Edge Windows beta: Release native node + engine, a
  self-contained operator app, a ZIP and an NSIS installer, gated by
  smoke tests. Output: out\release\<ReleaseId>\.

.DESCRIPTION
  1. Native build (Ninja, Release, real Zoom engine) + native tests.
  2. App tests, then a self-contained win-x64 publish (no .NET install needed).
  3. Stage: app publish + node, engines and the Zoom SDK runtime from the SDK bin directory.
  4. Gates on the STAGED folder: node --version, the node + fake engine answer
     a state request, the app renders a screen headlessly.
  5. Zip + Setup .exe + .sha256 files + build-manifest.json.
  6. Install only inside a disposable Windows x64 environment.

  Run from Windows PowerShell or pwsh (not Git Bash: it drops
  ProgramFiles(x86), which vswhere discovery needs). The tree must be clean.

.EXAMPLE
  .\scripts\package-release.ps1 -ZoomSdkDir C:\sdk\x64
#>
param(
  [string]$ReleaseId,
  [string]$ZoomSdkDir = $env:ZOOM_SDK_DIR,
  [string]$VcRedist,
  [version]$RuntimeVersion = '10.0.16',
  [switch]$SkipTests,
  [switch]$SelfSignedTestBeta,
  [switch]$AllowDirty
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'lib\test-signing.ps1')
. (Join-Path $PSScriptRoot 'lib\installer-inventory.ps1')
Set-Location $repo

function Step($text) { Write-Host ""; Write-Host "== $text ==" -ForegroundColor Cyan }
function Fail($text) { throw "package-release: $text" }

# Native tools write progress to stderr; under 'Stop' PowerShell 5.1 would turn
# that into a terminating error. Run them with 'Continue' and judge the exit code.
function Invoke-Native([scriptblock]$block, [string]$what) {
  $saved = $ErrorActionPreference
  $ErrorActionPreference = 'Continue'
  try { & $block } finally { $ErrorActionPreference = $saved }
  if ($LASTEXITCODE -ne 0) { Fail "$what failed (exit $LASTEXITCODE)" }
}

# ---------------------------------------------------------------- identity
$commit = (git rev-parse HEAD).Trim()
$short = $commit.Substring(0, 7)
$dirty = git status --porcelain
if ($dirty -and -not $AllowDirty) { Fail "the working tree is not clean; commit first (or -AllowDirty for a local trial)" }
$signer = $null
$signTool = $null
$label = 'unsigned local qualification'
if ($SelfSignedTestBeta) {
  if ($SkipTests -or $AllowDirty -or $dirty -or $env:CI) { Fail 'Test signing requires a clean, fully tested local build.' }
  if ($ReleaseId -cnotmatch "^test-beta-[0-9]{4}-[0-9]{2}-[0-9]{2}-$($short)$") { Fail 'Choose test-beta-YYYY-MM-DD-<short SHA> explicitly.' }
  $signer = (Get-EdgeTestSigner).Thumbprint
  $signTool = Get-EdgeSignTool
  $label = 'self-signed test beta - not publicly trusted'
} elseif (!$ReleaseId) {
  $ReleaseId = "local-$short-$(Get-Date -Format 'yyyyMMddHHmmss')"
}
if ($ReleaseId -cnotmatch '^[a-z0-9][a-z0-9-]{1,70}$') { Fail 'Invalid release ID.' }
[xml]$csproj = Get-Content (Join-Path $repo 'app\CoreVideoEdge.Desktop\CoreVideoEdge.Desktop.csproj')
$appVersion = ($csproj.Project.PropertyGroup | ForEach-Object { $_.Version } | Where-Object { $_ } | Select-Object -First 1)
if (-not $appVersion) { Fail 'no <Version> in CoreVideoEdge.Desktop.csproj' }

if (-not $ZoomSdkDir -or -not (Test-Path (Join-Path $ZoomSdkDir 'h\zoom_sdk.h'))) {
  Fail 'set ZOOM_SDK_DIR (or -ZoomSdkDir) to the Zoom Meeting SDK x64 folder containing h\zoom_sdk.h'
}
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) { Fail 'vswhere.exe not found (run from PowerShell, not Git Bash)' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { Fail 'Visual Studio with the C++ x64 tools is required' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
if (-not $VcRedist) {
  $VcRedist = Get-ChildItem (Join-Path $vs 'VC\Redist\MSVC') -Recurse -Filter 'vc_redist.x64.exe' -ErrorAction SilentlyContinue |
    Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
}
if (-not $VcRedist -or -not (Test-Path $VcRedist)) { Fail 'vc_redist.x64.exe not found; pass -VcRedist' }
$makensis = Join-Path ${env:ProgramFiles(x86)} 'NSIS\makensis.exe'
if (-not (Test-Path $makensis)) { Fail "NSIS not found at $makensis" }

$vcSignature = Get-AuthenticodeSignature -LiteralPath $VcRedist
if ($vcSignature.Status -ne 'Valid' -or $vcSignature.SignerCertificate.Subject -notmatch 'O=Microsoft Corporation') {
  Fail 'Expected the signed Microsoft VC++ redistributable.'
}
$out = Join-Path $repo "out\release\$ReleaseId"
if (Test-Path $out) { Fail "$out already exists; delete it or choose another -ReleaseId" }
New-Item -ItemType Directory -Path $out | Out-Null
$build = Join-Path $out 'native-build'
$stage = Join-Path $out 'CoreVideoEdge'
Write-Host "Release $ReleaseId  commit $commit  app $appVersion"

# ---------------------------------------------------------------- native
Step 'native build (Release, Ninja, real Zoom engine)'
$cmdFile = Join-Path $out 'build-native.cmd'
$lines = @(
  '@echo off',
  "call `"$vcvars`" >nul 2>nul",
  'if errorlevel 1 exit /b 1',
  "cmake -S `"$repo\native`" -B `"$build`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DEDGE_BUILD_ZOOM_ENGINE=ON -DZOOM_SDK_DIR=`"$ZoomSdkDir`"",
  'if errorlevel 1 exit /b 1',
  "cmake --build `"$build`"",
  'exit /b %errorlevel%'
)
[IO.File]::WriteAllText($cmdFile, ($lines -join "`r`n") + "`r`n")
Invoke-Native { cmd /c "`"$cmdFile`"" } 'native build'

if (-not $SkipTests) {
  Step 'native tests'
  Invoke-Native { & (Join-Path $build 'bin\corevideo-edge-tests.exe') } 'native tests'
  Step 'app tests'
  Invoke-Native { dotnet test (Join-Path $repo 'app\CoreVideoEdge.Tests\CoreVideoEdge.Tests.csproj') -c Release -p:Platform=x64 --nologo -v minimal } 'app tests'
}

# ---------------------------------------------------------------- app publish
Step 'app publish (self-contained win-x64)'
if ($RuntimeVersion.Major -ne 10 -or $RuntimeVersion.Minor -ne 0 -or $RuntimeVersion -lt [version]'10.0.16') {
  Fail 'Use the current .NET 10.0 servicing release (10.0.16 or later).'
}
$publish = Join-Path $out 'publish'
Invoke-Native {
  dotnet publish (Join-Path $repo 'app\CoreVideoEdge.Desktop\CoreVideoEdge.Desktop.csproj') -c Release -r win-x64 `
    --self-contained true -p:Platform=x64 -p:DebugType=None -p:DebugSymbols=false "-p:RuntimeFrameworkVersion=$RuntimeVersion" -o $publish --nologo -v minimal
} 'app publish'
if (-not (Test-Path (Join-Path $publish 'CoreVideoEdge.exe'))) { Fail 'publish produced no CoreVideoEdge.exe' }
if (-not (Test-Path (Join-Path $publish 'coreclr.dll'))) { Fail 'publish is not self-contained (no coreclr.dll)' }

# ---------------------------------------------------------------- stage
Step "stage $stage"
New-Item -ItemType Directory -Force $stage | Out-Null
Copy-Item (Join-Path $publish '*') $stage -Recurse
$edgeNative = @('corevideo-edge.exe', 'corevideo-edge-iso.exe', 'corevideo-zoom-engine.exe', 'corevideo-zoom-engine-fake.exe')
$edgeBinaries = $edgeNative + @('CoreVideoEdge.exe','CoreVideoEdge.dll','CoreVideoEdge.Core.dll')
foreach ($binary in $edgeNative) {
  Copy-Item -LiteralPath (Join-Path "$build\bin" $binary) -Destination $stage
}
$runtime = Join-Path $ZoomSdkDir 'bin'
$sdkFiles = @(Assert-EdgeSdkRuntime $runtime)
$sdk = Join-Path $runtime 'sdk.dll'
$sdkSignature = Get-AuthenticodeSignature -LiteralPath $sdk
if ($sdkSignature.Status -ne 'Valid' -or $sdkSignature.SignerCertificate.Subject -notmatch 'Zoom') {
  Fail 'Zoom SDK publisher verification failed.'
}
$sdkVersion = (Get-Item -LiteralPath $sdk).VersionInfo.FileVersion.Replace(',','.')
if ($sdkVersion -notmatch '^\d+\.\d+\.\d+\.\d+$') { Fail 'Unknown Zoom SDK version.' }
foreach ($item in Get-ChildItem -LiteralPath $runtime -Recurse -Force) {
  if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { Fail 'Unexpected redirect in SDK runtime.' }
  if (!$item.PSIsContainer -and $item.Extension -notin '.exe','.dll','.txt','.pcm','.manifest','.ini','.xml') {
    Fail 'Unexpected file in SDK runtime. Review the distribution inventory.'
  }
}
foreach ($item in Get-ChildItem -LiteralPath $runtime -Force) {
  if (Test-Path -LiteralPath (Join-Path $stage $item.Name)) { Fail "SDK filename collision: $($item.Name)" }
  Copy-Item -LiteralPath $item.FullName -Destination $stage -Recurse
}
foreach ($row in $sdkFiles) {
  if ((Get-FileHash -LiteralPath (Join-Path $stage $row.path)).Hash -ne $row.sha256) { Fail 'SDK staging mismatch.' }
}
$deps = Get-Content -LiteralPath (Join-Path $stage 'CoreVideoEdge.deps.json') -Raw | ConvertFrom-Json
$components = @($deps.libraries.PSObject.Properties.Name | Sort-Object)
if ("runtimepack.Microsoft.NETCore.App.Runtime.win-x64/$RuntimeVersion" -notin $components) {
  Fail 'The published runtime does not match the specified version.'
}
$runtimePath = Join-Path $HOME ".nuget\packages\microsoft.netcore.app.runtime.win-x64\$RuntimeVersion\runtimes\win-x64\native\coreclr.dll"
if ($env:NUGET_PACKAGES) {
  $runtimePath = Join-Path $env:NUGET_PACKAGES "microsoft.netcore.app.runtime.win-x64\$RuntimeVersion\runtimes\win-x64\native\coreclr.dll"
}
if ((Get-FileHash -LiteralPath (Join-Path $stage 'coreclr.dll')).Hash -ne (Get-FileHash -LiteralPath $runtimePath).Hash) {
  Fail 'The staged runtime does not match the restored runtime pack.'
}
Copy-Item -LiteralPath (Join-Path $repo 'README.md') -Destination $stage
foreach ($binary in $edgeBinaries) {
  $path = Join-Path $stage $binary
  if (!(Test-Path -LiteralPath $path -PathType Leaf)) { Fail "Missing $binary" }
  if ($signer) { Set-EdgeTestSignature $path $signTool $signer }
}
if ($signer) {
  [IO.File]::WriteAllText((Join-Path $stage 'TEST-BETA.txt'),
    'Self-signed test beta. Windows may warn about the publisher. Do not install a new root certificate. Verify the release hashes and keep a separate recorder.')
}

# ---------------------------------------------------------------- gates
function Test-Payload([string]$dir, [string]$label) {
  Step "gates on the $label copy"
  $node = Join-Path $dir 'corevideo-edge.exe'

  $v = & $node --version
  if ($LASTEXITCODE -ne 0 -or "$v" -notmatch '^corevideo-edge ') { Fail "$label node --version failed: $v" }
  Write-Host "  node: $v"

  # The node + fake engine answer a state request, then quit on stdin EOF.
  $psi = New-Object System.Diagnostics.ProcessStartInfo
  $psi.FileName = $node
  $psi.Arguments = '--fake'
  $psi.WorkingDirectory = $dir
  $psi.UseShellExecute = $false
  $psi.RedirectStandardInput = $true
  $psi.RedirectStandardOutput = $true
  $psi.RedirectStandardError = $true
  $psi.CreateNoWindow = $true
  $p = [System.Diagnostics.Process]::Start($psi)
  $errTask = $p.StandardError.ReadToEndAsync()
  $p.StandardInput.WriteLine('{"cmd":"state","id":"gate"}')
  $p.StandardInput.Flush()
  $sawState = $false; $sawEngine = $false
  $deadline = (Get-Date).AddSeconds(20)
  while ((Get-Date) -lt $deadline -and -not ($sawState -and $sawEngine)) {
    $readTask = $p.StandardOutput.ReadLineAsync()
    if (-not $readTask.Wait(5000)) { break }
    $line = $readTask.Result
    if ($null -eq $line) { break }
    if ($line -match '"type"\s*:\s*"state"') {
      $sawState = $true
      if ($line -match '"engineKind"\s*:\s*"fake"') { $sawEngine = $true }
    }
  }
  $p.StandardInput.Close()
  if (-not $p.WaitForExit(15000)) { $p.Kill(); Fail "$label node did not quit on stdin EOF" }
  if ($p.ExitCode -ne 0) { Fail 'Node exited with an error.' }
  if (-not $sawState) { Fail "$label node sent no state line. stderr: $($errTask.Result)" }
  if (-not $sawEngine) { Fail "$label node never reported the fake engine. stderr: $($errTask.Result)" }
  Write-Host "  node + fake engine: state OK, clean exit ($($p.ExitCode))"

  # The self-contained app starts and renders a real screen without a window.
  $png = Join-Path $out "gate-$label-routing.png"
  $fixture = Join-Path $repo 'docs\screenshots\fixtures\state-in-meeting.json'
  $app = Start-Process -FilePath (Join-Path $dir 'CoreVideoEdge.exe') -ArgumentList @('--screenshot', "`"$fixture`"", 'routing', "`"$png`"") `
    -WorkingDirectory $dir -PassThru -Wait -WindowStyle Hidden
  if ($app.ExitCode -ne 0 -or -not (Test-Path $png) -or (Get-Item $png).Length -lt 10000) {
    Fail "$label app could not render the Routing screen (exit $($app.ExitCode))"
  }
  Write-Host "  app: rendered Routing headlessly ($([math]::Round((Get-Item $png).Length / 1KB)) KB)"
}
Test-Payload $stage 'staged'

# ---------------------------------------------------------------- manifest
Step 'manifest, zip, installer'
$inventory = @(Get-EdgePayloadInventory $stage)
$files = Get-ChildItem $stage -Recurse -File -Force
$exeHashes = [ordered]@{}
foreach ($exe in 'CoreVideoEdge.exe', 'corevideo-edge.exe', 'corevideo-edge-iso.exe', 'corevideo-zoom-engine.exe', 'corevideo-zoom-engine-fake.exe') {
  $exeHashes[$exe] = (Get-FileHash (Join-Path $stage $exe) -Algorithm SHA256).Hash.ToLowerInvariant()
}
$nodeVersion = ((& (Join-Path $stage 'corevideo-edge.exe') --version) -replace '^corevideo-edge ', '').Trim()
$manifest = [ordered]@{
  product        = 'CoreVideo Edge'
  releaseId      = $ReleaseId
  commit         = $commit
  appVersion     = $appVersion
  nodeVersion    = $nodeVersion
  dotnetRuntime  = $RuntimeVersion.ToString()
  zoomSdk        = $sdkVersion
  buildLabel     = $label
  signer         = $signer
  components     = $components
  files          = $inventory
  vcRedistSha256 = (Get-FileHash -LiteralPath $VcRedist).Hash.ToLowerInvariant()
  builtAt        = (Get-Date).ToUniversalTime().ToString('o')
  fileCount      = $files.Count
  payloadBytes   = ($files | Measure-Object Length -Sum).Sum
  executables    = $exeHashes
  testsRun       = (-not $SkipTests)
}
$manifestJson = $manifest | ConvertTo-Json -Depth 6
$utf8 = New-Object System.Text.UTF8Encoding($false)
[IO.File]::WriteAllText((Join-Path $stage 'build-manifest.json'), $manifestJson, $utf8)
[IO.File]::WriteAllText((Join-Path $out 'build-manifest.json'), $manifestJson, $utf8)

$manifestHash = (Get-FileHash -LiteralPath (Join-Path $out 'build-manifest.json')).Hash
Assert-EdgePayload $stage $inventory $manifestHash $signer $edgeBinaries
New-EdgeRemovalLists $stage $out
$zip = Join-Path $out "CoreVideoEdge-$ReleaseId-win-x64.zip"
Invoke-Native { tar.exe -a -c -f $zip -C $out CoreVideoEdge } 'zip'

$unpacked = Join-Path $out 'zip-test'
New-Item -ItemType Directory -Path $unpacked | Out-Null
Invoke-Native { tar.exe -xf $zip -C $unpacked } 'zip readback'
Assert-EdgePayload (Join-Path $unpacked 'CoreVideoEdge') $inventory $manifestHash $signer $edgeBinaries

$setup = Join-Path $out "CoreVideoEdge-$ReleaseId-Setup.exe"
$icon = Join-Path $repo 'app\CoreVideoEdge.Desktop\Assets\CoreVideoEdge.ico'
$nsi = Join-Path $repo 'scripts\installer\CoreVideoEdge.nsi'
$defines = @("/DRELEASE_ID=$ReleaseId", "/DAPP_VERSION=$appVersion", "/DSTAGE_DIR=$stage",
  "/DVCREDIST=$VcRedist", "/DOUTFILE=$setup", "/DICON=$icon", "/DBUILD_LABEL=$label",
  "/DLOCK_LIST=$out\locks.nsh", "/DREMOVE_LIST=$out\remove.nsh")
if ($signer) { $defines += @("/DSIGN_TOOL=$signTool", "/DSIGNER=$signer") }
Invoke-Native { & $makensis /V2 @defines $nsi } 'makensis'
if ($signer) { Set-EdgeTestSignature $setup $signTool $signer }

foreach ($asset in $zip, $setup, (Join-Path $out 'build-manifest.json')) {
  $hash = (Get-FileHash $asset -Algorithm SHA256).Hash.ToLowerInvariant()
  [IO.File]::WriteAllText("$asset.sha256", "$hash  $(Split-Path $asset -Leaf)`n", $utf8)
}

Step 'done'
Get-ChildItem $out -File | Where-Object { $_.Extension -in '.zip', '.exe', '.sha256', '.json' } |
  ForEach-Object { '{0,-60} {1,8:N1} MB' -f $_.Name, ($_.Length / 1MB) }

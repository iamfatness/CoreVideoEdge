# SDK-free trial with dummy files. No installer execution, signing, network or tag creation.
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\..\lib\installer-inventory.ps1"
. "$PSScriptRoot\..\lib\beta-assets.ps1"
$root = Join-Path ([IO.Path]::GetTempPath()) ('Edge asset test ' + [guid]::NewGuid().ToString('N'))
$payload = Join-Path $root 'input'
$stage = Join-Path $payload 'CoreVideoEdge'
$null = New-Item -ItemType Directory -Path $stage -Force
$id = 'local-fixture'
$sha = '0' * 40
$names = @(Get-EdgeAssetNames $id)
if ($names.Count -ne 6) { throw 'Expected three downloads with sidecars.' }
function Assert-Rejected([scriptblock]$Action, [string]$Reason) {
  try { $null = & $Action }
  catch {
    if ($_.Exception.Message -like "*$Reason*") { return }
    throw
  }
  throw "Expected refusal for $Reason"
}
function Write-Checksums {
  foreach ($name in $names | Where-Object { !$_.EndsWith('.sha256') }) {
    $path = Join-Path $root $name
    $hash = (Get-FileHash -LiteralPath $path).Hash.ToLowerInvariant()
    [IO.File]::WriteAllText("$path.sha256", "$hash  $name")
  }
}
foreach ($binary in 'corevideo-edge.exe','corevideo-edge-iso.exe','corevideo-zoom-engine.exe',
         'corevideo-zoom-engine-fake.exe','CoreVideoEdge.exe','CoreVideoEdge.dll','CoreVideoEdge.Core.dll') {
  [IO.File]::WriteAllText((Join-Path $stage $binary), "Synthetic fixture $binary")
}
$files = @(Get-EdgePayloadInventory $stage)
$manifest = [ordered]@{
  product='CoreVideo Edge'; releaseId=$id; commit=$sha; testsRun=$true; zoomSdk='7.1.5.43953'
  dotnetRuntime='10.0.16'; buildLabel='unsigned local qualification'; files=$files; fileCount=$files.Count
}
[IO.File]::WriteAllText((Join-Path $root $names[4]), ($manifest | ConvertTo-Json -Depth 6))
Copy-Item -LiteralPath (Join-Path $root $names[4]) -Destination $stage
[IO.File]::WriteAllText((Join-Path $root $names[0]),'dummy')
$zip = Join-Path $root $names[2]
[IO.Compression.ZipFile]::CreateFromDirectory($payload, $zip)
Write-Checksums
$valid = Test-EdgeAssets $root $id $sha '' -LocalTrial
if ($valid.Count -ne 6) { throw 'Missing hashes.' }
Assert-Rejected { Get-EdgeAssetNames '..\escape' } 'Invalid build identifier'
Assert-Rejected { Test-EdgeAssets $root $id $sha '' } 'self-signed test beta'
Assert-Rejected { Test-EdgeAssets $root $id ('1' * 40) '' -LocalTrial } 'manifest identity'
[IO.File]::AppendAllText((Join-Path $root $names[0]),'changed')
Assert-Rejected { Test-EdgeAssets $root $id $sha '' -LocalTrial } 'Checksum mismatch'
$archive = [IO.Compression.ZipFile]::Open($zip,[IO.Compression.ZipArchiveMode]::Update)
try { $null = $archive.CreateEntry('CoreVideoEdge/unexpected.txt') } finally { $archive.Dispose() }
Write-Checksums
Assert-Rejected { Test-EdgeAssets $root $id $sha '' -LocalTrial } 'Unexpected payload file count'
$archive = [IO.Compression.ZipFile]::Open($zip,[IO.Compression.ZipArchiveMode]::Update)
try { $null = $archive.CreateEntry('CoreVideoEdge/../escape.txt') } finally { $archive.Dispose() }
Write-Checksums
Assert-Rejected { Test-EdgeAssets $root $id $sha '' -LocalTrial } 'Unexpected ZIP path'
[IO.File]::WriteAllText((Join-Path $stage 'edge.json'),'non-secret fixture')
Assert-Rejected { Get-EdgePayloadInventory $stage } 'private or test file'
Write-Host 'Release asset fixture passed integrity, commit, signer-mode, path, privacy and file-count checks.'

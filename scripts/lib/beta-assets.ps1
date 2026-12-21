# This list is the entire public release surface. Never glob out/release.
function Get-EdgeAssetNames([string]$Id) {
  if ($Id -cnotmatch '^[a-z0-9][a-z0-9-]{1,70}$') { throw 'Invalid build identifier.' }
  foreach ($name in "CoreVideoEdge-$Id-Setup.exe", "CoreVideoEdge-$Id-win-x64.zip", 'build-manifest.json') {
    $name
    "$name.sha256"
  }
}

function Get-EdgeOwnedBinaries {
  'CoreVideoEdge.exe','corevideo-edge.exe','corevideo-edge-iso.exe','corevideo-zoom-engine.exe',
    'corevideo-zoom-engine-fake.exe','CoreVideoEdge.dll','CoreVideoEdge.Core.dll'
}

function Test-EdgeAssets([string]$Directory, [string]$Id, [string]$Commit, [string]$Signer, [switch]$LocalTrial) {
  $names = @(Get-EdgeAssetNames $Id)
  if ($Commit -cnotmatch '^[a-f0-9]{40}$') { throw 'Expected a full git commit.' }
  $digests = @{}
  foreach ($name in $names) {
    $path = Join-Path $Directory $name
    $item = Get-Item -LiteralPath $path -Force
    if ($item.PSIsContainer -or !$item.Length -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
      throw "Missing, empty or redirected release asset $name"
    }
    $digests[$name] = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($name.EndsWith('.sha256')) {
      $base = $name.Substring(0,$name.Length-7)
      if ([IO.File]::ReadAllText($item.FullName).TrimEnd() -cne "$($digests[$base])  $base") { throw "Checksum mismatch for $base" }
    }
  }
  $manifest = Get-Content -LiteralPath (Join-Path $Directory 'build-manifest.json') -Raw | ConvertFrom-Json
  if ($manifest.product -cne 'CoreVideo Edge' -or $manifest.commit -cne $Commit -or $manifest.releaseId -cne $Id -or
      $manifest.fileCount -ne $manifest.files.Count -or $manifest.testsRun -isnot [bool] -or !$manifest.testsRun -or
      $manifest.zoomSdk -ne '7.1.5.43953' -or $manifest.dotnetRuntime -notmatch '^10\.0\.\d+$' -or
      [version]$manifest.dotnetRuntime -lt [version]'10.0.16') { throw 'Unexpected manifest identity or tests.' }
  $owned = @(Get-EdgeOwnedBinaries)
  if ($LocalTrial) {
    if ($Signer -or $manifest.signer -or !$Id.StartsWith('local-') -or $manifest.buildLabel -ne 'unsigned local qualification') {
      throw 'Expected an unsigned local trial.'
    }
  } else {
    if ($Id -cnotmatch "^test-beta-[0-9]{4}-[0-9]{2}-[0-9]{2}-$($Commit.Substring(0,7))$" -or
        $manifest.buildLabel -cne 'self-signed test beta - not publicly trusted' -or
        $Signer -notmatch '^[a-f0-9]{40}$' -or $manifest.signer -ne $Signer -or $manifest.dirty -isnot [bool] -or $manifest.dirty) {
      throw 'Expected a clean, self-signed test beta from the selected commit and certificate.'
    }
    Assert-EdgeTestSignature (Join-Path $Directory $names[0]) $Signer
  }
  # Only read a local build or a byte-for-byte match to the reviewed local ZIP.
  $scratch = Join-Path ([IO.Path]::GetFullPath($Directory)) ('verify-' + [guid]::NewGuid().ToString('N'))
  New-Item -ItemType Directory -Path $scratch | Out-Null
  $archive = [IO.Compression.ZipFile]::OpenRead((Join-Path $Directory $names[2]))
  try {
    $files = @{}
    foreach ($entry in $archive.Entries) {
      $rel = $entry.FullName
      if ($rel -cnotmatch '^CoreVideoEdge/[\w .()+/-]*$' -or $rel -match '(^|/)\.{1,2}(/|$)|//' -or
          $files.ContainsKey($rel)) { throw 'Unexpected ZIP path.' }
      $files[$rel]=$true
    }
  } finally { $archive.Dispose() }
  [IO.Compression.ZipFile]::ExtractToDirectory((Join-Path $Directory $names[2]),$scratch)
  $stage = Join-Path $scratch 'CoreVideoEdge'
  Assert-EdgePayload $stage $manifest.files $digests['build-manifest.json'] $Signer $owned
  foreach ($exe in $owned) {
    if (!(Test-Path -LiteralPath (Join-Path $stage $exe) -PathType Leaf)) { throw "Missing $exe" }
  }
  if (!$LocalTrial -and !(Test-Path -LiteralPath (Join-Path $stage 'TEST-BETA.txt'))) { throw 'Missing beta trust notice.' }
  return $digests
}

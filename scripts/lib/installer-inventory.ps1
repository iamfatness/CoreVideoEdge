# The uninstaller is compiled with the precise inventory from this build.
# Do not read file names from the installed copy or remove directories recursively.
function New-EdgeRemovalLists([string]$Stage, [string]$Out) {
  $locks = New-Object System.Collections.Generic.List[string]
  $remove = New-Object System.Collections.Generic.List[string]
  $prefix = (Get-Item -LiteralPath $Stage).FullName.TrimEnd('\') + '\'
  $items = @(Get-ChildItem -LiteralPath $Stage -Force -Recurse | Sort-Object FullName -Descending)
  if (!$items.Count) { throw 'Empty installer payload.' }
  foreach ($item in $items) {
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Unexpected redirected payload.' }
    $rel = $item.FullName.Substring($prefix.Length)
    if ($rel -notmatch '^[\w .()\\+-]+$' -or $rel.Length -gt 240) { throw "Unsupported payload filename $rel" }
    $path = '"$INSTDIR\' + $rel + '"'
    if ($item.PSIsContainer) {
      $remove.Add('RMDir ' + $path)
    } else {
      $locks.Add('${If} ${FileExists} ' + $path)
      $locks.Add('  Push ' + $path)
      $locks.Add('  Call un.CheckUnlocked')
      $locks.Add('${EndIf}')
      $remove.Add('Delete ' + $path)
    }
  }
  $utf8 = New-Object System.Text.UTF8Encoding($true)
  [IO.File]::WriteAllLines((Join-Path $Out 'locks.nsh'), $locks.ToArray(), $utf8)
  [IO.File]::WriteAllLines((Join-Path $Out 'remove.nsh'), $remove.ToArray(), $utf8)
}

function Get-EdgePayloadInventory([string]$Stage) {
  $root = (Get-Item -LiteralPath $Stage).FullName.TrimEnd('\') + '\'
  foreach ($file in (Get-ChildItem -LiteralPath $Stage -Recurse -Force -File | Sort-Object FullName)) {
    $rel = $file.FullName.Substring($root.Length)
    if ($file.Attributes -band [IO.FileAttributes]::ReparsePoint -or
        $rel -match '(^|\\)(\.env|edge\.json|.*-lab\.exe|.*\.pdb|.*\.mp4|.*\.log|.*\.zip|.*\.pfx|.*\.pem|.*\.key|.*\.jsonl)$') {
      throw "Unexpected private or test file $rel"
    }
    [ordered]@{ path=$rel; bytes=$file.Length; sha256=(Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant() }
  }
}

function Assert-EdgeSdkRuntime([string]$Runtime) {
  # Pin the reviewed distributable bin tree, including resources. Do not ship
  # extra files that may be present in a developer's SDK directory.
  $rows = @(Get-EdgePayloadInventory $Runtime)
  $canonical = ($rows | ForEach-Object { "$($_.path) $($_.sha256)" }) -join [char]10
  $sha = [Security.Cryptography.SHA256]::Create()
  try {
    $digest = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($canonical))).Replace('-','')
  } finally { $sha.Dispose() }
  if ($rows.Count -ne 153 -or $digest -ne '4285E78495DD7CB3B4741C17168287B8DD1B6306B9B5E40B4FBACEFD72D74E81') {
    throw 'Expected the reviewed 7.1.5.43953 x64 SDK runtime. Review changes before updating the pin.'
  }
  return $rows
}

function Assert-EdgePayload([string]$Stage, $Inventory, [string]$ManifestHash, [string]$Signer, [string[]]$Binaries, [switch]$Installed) {
  $expected = @{'build-manifest.json'=$true}
  if ($Installed) { $expected['Uninstall.exe'] = $true }
  foreach ($row in $Inventory) {
    if (!$row.path -or $row.path -notmatch '^[\w .()\\+-]+$' -or $row.path -match '(^|\\)\.{1,2}(\\|$)|^\\' -or $expected.ContainsKey($row.path)) {
      throw 'Invalid or duplicate payload inventory path.'
    }
    $expected[$row.path] = $true
  }
  $actual = @(Get-ChildItem -LiteralPath $Stage -Recurse -Force)
  if ($actual | Where-Object { ($_.Attributes -band [IO.FileAttributes]::ReparsePoint) }) { throw 'Redirected payload.' }
  if (@($actual | Where-Object { !$_.PSIsContainer }).Count -ne $expected.Count) { throw 'Unexpected payload file count.' }
  if ($Installed -and !(Test-Path -LiteralPath (Join-Path $Stage 'Uninstall.exe') -PathType Leaf)) { throw 'Missing uninstaller.' }
  foreach ($row in $Inventory) {
    $file = Join-Path $Stage $row.path
    if (!(Test-Path -LiteralPath $file -PathType Leaf) -or (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $row.sha256) {
      throw "Payload mismatch on $($row.path)"
    }
  }
  if ((Get-FileHash -LiteralPath (Join-Path $Stage 'build-manifest.json') -Algorithm SHA256).Hash -ne $ManifestHash) {
    throw 'Payload manifest mismatch.'
  }
  if ($Signer) {
    foreach ($binary in $Binaries) { Assert-EdgeTestSignature (Join-Path $Stage $binary) $Signer }
  }
}

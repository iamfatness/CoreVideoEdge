# Verify an existing installation in a disposable user profile. Does not install or uninstall.
[CmdletBinding(DefaultParameterSetName='Signed')]
param(
  [Parameter(Mandatory)][ValidatePattern('^[a-f0-9]{64}$')][string]$ManifestSha256,
  [Parameter(Mandatory,ParameterSetName='Signed')][ValidatePattern('^[a-f0-9]{40}$')][string]$Signer,
  [Parameter(Mandatory,ParameterSetName='Trial')][switch]$LocalTrial
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\lib\test-signing.ps1"
. "$PSScriptRoot\lib\installer-inventory.ps1"
. "$PSScriptRoot\lib\beta-assets.ps1"
. "$PSScriptRoot\lib\launch-check.ps1"
$registration = Get-ItemProperty -LiteralPath 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\CoreVideoEdge'
$target = (Get-Item -LiteralPath $registration.InstallLocation).FullName
$path = Join-Path $target 'build-manifest.json'
if ((Get-FileHash -LiteralPath $path).Hash -ne $ManifestSha256) { throw 'Expected a separately verified manifest hash.' }
$manifest = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json
if ($manifest.product -cne 'CoreVideo Edge' -or $manifest.releaseId -cne $registration.DisplayVersion -or
    $manifest.commit -cnotmatch '^[a-f0-9]{40}$' -or
    $manifest.fileCount -ne $manifest.files.Count -or
    $registration.UninstallString -ne ('"' + (Join-Path $target 'Uninstall.exe') + '"')) {
  throw 'Installed release or registration mismatch.'
}
if ($LocalTrial) {
  if ($manifest.signer -or !$manifest.releaseId.StartsWith('local-')) { throw 'Expected a local unsigned trial.' }
} else {
  if (!$Signer -or $manifest.signer -ne $Signer -or !$manifest.releaseId.StartsWith('test-beta-')) {
    throw 'Test beta signer mismatch.'
  }
  Assert-EdgeTestSignature (Join-Path $target 'Uninstall.exe') $Signer
}
Assert-EdgePayload $target $manifest.files $ManifestSha256 $Signer (Get-EdgeOwnedBinaries) -Installed
$shortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'CoreVideo Edge.lnk'
if (!(Test-Path -LiteralPath $shortcut -PathType Leaf) -or
    (New-Object -ComObject WScript.Shell).CreateShortcut($shortcut).TargetPath -ne (Join-Path $target 'CoreVideoEdge.exe')) {
  throw 'Start menu points to the wrong installation.'
}
$out = Join-Path ([IO.Path]::GetTempPath()) ('EdgeLaunch-' + [guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $out
Test-EdgeLaunch $target 'installed' (Split-Path -Parent $PSScriptRoot) $out
Write-Host "Launch and inventory checks passed for $($manifest.releaseId) at $($manifest.commit)."

# Run only from the release owner's trusted Windows workstation, never PR CI.
# The default operation is read-only. Publication is deliberately a separate switch.
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$ReleaseId,
  [Parameter(Mandatory)][string]$Evidence,
  [Parameter(Mandatory)][string]$PublicNotes,
  [switch]$Publish,
  [switch]$VerifyRemote
)
$ErrorActionPreference = 'Stop'
if ($env:CI -or ($Publish -and $VerifyRemote)) { throw 'Use one operation on a trusted workstation.' }
$repo = 'iamfatness/CoreVideoEdge'
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
. "$PSScriptRoot\lib\test-signing.ps1"
. "$PSScriptRoot\lib\installer-inventory.ps1"
. "$PSScriptRoot\lib\beta-assets.ps1"
. "$PSScriptRoot\lib\qualification.ps1"
$commit = git rev-parse HEAD
if ($LASTEXITCODE -or $commit -cnotmatch '^[a-f0-9]{40}$') { throw 'Missing checkout.' }
$changed = git status --porcelain
if ($LASTEXITCODE -or $changed) { throw 'Use a clean checkout of the integrated commit.' }
$names = @(Get-EdgeAssetNames $ReleaseId)
$folder = Join-Path $root "out\release\$ReleaseId"
$signer = (Get-EdgeTestSigner).Thumbprint
$review = Get-Content -LiteralPath $Evidence -Raw | ConvertFrom-Json
$notesPath = (Get-Item -LiteralPath $PublicNotes).FullName
$notes = [IO.File]::ReadAllText($notesPath)
Assert-EdgeQualification $review $commit $ReleaseId $signer
if ($review.notesSha256 -isnot [string] -or $review.notesSha256 -ne (Get-FileHash -LiteralPath $notesPath).Hash -or
    $notes -notmatch 'self-signed test beta' -or $notes -notmatch 'known limitations' -or
    !$notes.Contains($commit) -or !$notes.Contains($ReleaseId) -or !$notes.Contains($signer)) {
  throw 'Review the commit, notes, known limitations, signer and release identity.'
}
$hashes = Test-EdgeAssets $folder $ReleaseId $commit $signer
foreach ($name in $names) {
  if ($review.assets.$name -isnot [string] -or $review.assets.$name -ne $hashes[$name]) { throw "Unreviewed asset $name" }
}
if (!$VerifyRemote) {
  Assert-EdgeIntegratedCandidate $commit $ReleaseId
  if (!$Publish) { Write-Host 'Local release checks passed. No tag or release created.'; return }
  foreach ($file in $names) {
    if ((Get-FileHash -LiteralPath (Join-Path $folder $file)).Hash -ne $hashes[$file]) { throw 'Asset changed.' }
  }
  if ($review.notesSha256 -ne (Get-FileHash -LiteralPath $notesPath).Hash) { throw 'Public notes changed.' }
  $assets = @($names | ForEach-Object { Join-Path $folder $_ })
  $null = Invoke-EdgeGitHub api "repos/$repo/git/refs" -X POST -f "ref=refs/tags/$ReleaseId" -f "sha=$commit"
  Invoke-EdgeGitHub release create $ReleaseId --repo $repo --verify-tag --prerelease --latest=false --title "CoreVideo Edge $ReleaseId (self-signed test beta)" --notes-file $notesPath @assets
}
$tag = Read-EdgeGitHub "git/ref/tags/$ReleaseId"
$published = Read-EdgeGitHub "releases/tags/$ReleaseId"
if ($tag.object.type -ne 'commit' -or $tag.object.sha -cne $commit -or $published.draft -or !$published.prerelease -or
    $published.tag_name -cne $ReleaseId -or $published.assets.Count -ne $names.Count -or
    ($published.body -replace '\r','').Trim() -cne ($notes -replace '\r','').Trim()) { throw 'Remote release mismatch.' }
$downloads = Join-Path $folder ('downloads-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $downloads | Out-Null
foreach ($name in $names) {
  $asset = @($published.assets | Where-Object name -ceq $name)
  $url = "https://github.com/$repo/releases/download/$ReleaseId/$name"
  if ($asset.Count -ne 1 -or $asset[0].browser_download_url -cne $url) { throw 'Unexpected release asset.' }
  $file = Join-Path $downloads $name
  Invoke-WebRequest -Uri $url -OutFile $file
  if ((Get-FileHash -LiteralPath $file).Hash -ne $hashes[$name]) { throw "Download mismatch on $name" }
}
$null = Test-EdgeAssets $downloads $ReleaseId $commit $signer
$published.html_url
$published.assets | Select-Object name, browser_download_url

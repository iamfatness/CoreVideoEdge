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
function Invoke-EdgeGitHub {
  $output = & gh @args
  if ($LASTEXITCODE) { throw 'GitHub command failed. Check release state before retrying.' }
  return $output
}
function Read-EdgeGitHub([string]$Path) {
  return (Invoke-EdgeGitHub api "repos/$repo/$Path" | ConvertFrom-Json)
}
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
if ($review.commit -cne $commit -or $review.releaseId -cne $ReleaseId -or $review.signer -ne $signer -or
    $review.notesSha256 -ne (Get-FileHash -LiteralPath $notesPath).Hash -or
    $notes -notmatch 'self-signed test beta' -or $notes -notmatch 'known limitations' -or
    !$notes.Contains($commit) -or !$notes.Contains($ReleaseId) -or !$notes.Contains($signer)) {
  throw 'Review the commit, notes, known limitations, signer and release identity.'
}
# Private attestations are a guard against missing checks. Human review of
# the actual observations, live participation and approval is still required.
foreach ($gate in 'security','windowsCI','writerFaults','volumeFaults','recovery','identity','comms',
    'preflight','sync','cycles','hour','fullLoad','ndi','srt','liveZoomPro','fullShow','independentBackup',
    'editorial','redaction','redistribution','install','upgrade','rollback','uninstall','signatures','publicAssets',
    'productionApproval','engineeringApproval') {
  $row = $review.gates.$gate
  if ($row.status -cne 'pass' -or $row.commit -cne $commit -or
      [string]::IsNullOrWhiteSpace($row.owner) -or [string]::IsNullOrWhiteSpace($row.evidence)) {
    throw "Missing qualification evidence for $gate"
  }
}
foreach ($gate in 'liveZoomPro','fullShow','independentBackup') {
  if ($review.gates.$gate.live -isnot [bool] -or !$review.gates.$gate.live) { throw 'Live gates require observed live results.' }
}
$hashes = Test-EdgeAssets $folder $ReleaseId $commit $signer
foreach ($name in $names) {
  if ($review.assets.$name -ne $hashes[$name]) { throw "Unreviewed asset $name" }
}
if (!$VerifyRemote) {
  $main = Read-EdgeGitHub 'commits/main'
  if ($main.sha -cne $commit) { throw 'Requalify the integrated main commit.' }
  $checks = Read-EdgeGitHub "commits/$commit/check-runs?per_page=100"
  # The aggregate CodeQL check is PR-only on this repository. Require
  # the actual main analyses for the integrated commit and every language.
  $analyses = Read-EdgeGitHub 'code-scanning/analyses?ref=refs/heads/main&per_page=100'
  foreach ($language in 'c-cpp','csharp','javascript-typescript') {
    $analysis = $analyses | Where-Object {
      $_.commit_sha -ceq $commit -and $_.category -ceq "/language:$language" -and $_.tool.name -eq 'CodeQL'
    } | Select-Object -First 1
    if (!$analysis -or $analysis.error -or $analysis.results_count -ne 0) {
      throw "Integrated CodeQL evidence missing or failed for $language"
    }
  }
  foreach ($name in 'windows','miniaudio','Analyze (c-cpp)','Analyze (csharp)','Analyze (javascript-typescript)') {
    $matchesForCheck = @($checks.check_runs | Where-Object { $_.name -ceq $name -and $_.app.slug -eq 'github-actions' })
    if (!$matchesForCheck.Count -or @($matchesForCheck | Where-Object conclusion -ne 'success').Count) {
      throw "Missing or failed integrated check $name"
    }
  }
  foreach ($path in 'code-scanning/alerts?state=open','dependabot/alerts?state=open','secret-scanning/alerts?state=open') {
    $count = Invoke-EdgeGitHub api "repos/$repo/$path" --jq 'length'
    if ("$count" -ne '0') { throw 'Open security alerts require review.' }
  }
  foreach ($number in 1..29) {
    $alert = Read-EdgeGitHub "code-scanning/alerts/$number"
    if ($alert.state -ne 'fixed' -or $alert.rule.id -ne 'cpp/integer-multiplication-cast-to-long') {
      throw "Confirm the fix on main for CodeQL alert $number."
    }
  }
  $refs = Read-EdgeGitHub "git/matching-refs/tags/$ReleaseId"
  $releases = Invoke-EdgeGitHub api --paginate "repos/$repo/releases?per_page=100" --jq '.[].tag_name'
  if (($refs | Where-Object ref -eq "refs/tags/$ReleaseId") -or $ReleaseId -in $releases) {
    throw 'Existing tag or release. Stop and review.'
  }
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

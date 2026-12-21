# These checks are read-only. They are shared by the trusted local signing
# and release paths. No function in this file signs, tags or publishes.
function Get-EdgeQualificationGates {
  'security','windowsCI','writerFaults','volumeFaults','recovery','identity','comms',
    'preflight','sync','cycles','hour','fullLoad','ndi','srt','liveZoomPro','fullShow','independentBackup',
    'editorial','redaction','redistribution','install','upgrade','rollback','uninstall','signatures','publicAssets',
    'productionApproval','engineeringApproval'
}

function New-EdgeQualificationRecord([string]$Commit) {
  if ($Commit -cnotmatch '^[a-f0-9]{40}$') { throw 'Expected a full git commit.' }
  $gates = [ordered]@{}
  foreach ($gate in Get-EdgeQualificationGates) {
    $row = [ordered]@{ status='untested'; commit=$Commit; owner=''; evidence='' }
    if ($gate -in 'liveZoomPro','fullShow','independentBackup') { $row.live = $false }
    $gates[$gate] = $row
  }
  [ordered]@{ commit=$Commit; releaseId=''; signer=''; gates=$gates; notesSha256=''; assets=[ordered]@{} }
}

# Human review of the measured results and approvals remains mandatory.
function Assert-EdgeQualification($Review, [string]$Commit, [string]$ReleaseId, [string]$Signer, [switch]$BeforeSigning) {
  if ($Review.commit -isnot [string] -or $Review.commit -cne $Commit -or
      $Review.releaseId -isnot [string] -or $Review.releaseId -cne $ReleaseId -or
      $Review.signer -isnot [string] -or $Review.signer -ne $Signer -or
      $Review.gates -isnot [pscustomobject]) { throw 'Qualification identity mismatch.' }
  foreach ($gate in Get-EdgeQualificationGates) {
    if ($BeforeSigning -and $gate -in 'signatures','publicAssets') { continue }
    $row = $Review.gates.$gate
    if ($row -isnot [pscustomobject] -or $row.status -isnot [string] -or $row.status -cne 'pass' -or
        $row.commit -isnot [string] -or $row.commit -cne $Commit -or
        $row.owner -isnot [string] -or [string]::IsNullOrWhiteSpace($row.owner) -or
        $row.evidence -isnot [string] -or [string]::IsNullOrWhiteSpace($row.evidence)) {
      throw "Missing qualification evidence for $gate"
    }
    if ($gate -in 'liveZoomPro','fullShow','independentBackup' -and
        ($row.live -isnot [bool] -or !$row.live)) { throw "Observed live results required for $gate" }
  }
}

function Invoke-EdgeGitHub {
  $output = & gh @args
  if ($LASTEXITCODE) { throw 'GitHub command failed. Check release state before retrying.' }
  return $output
}
function Read-EdgeGitHub([string]$Path) {
  return (Invoke-EdgeGitHub api "repos/iamfatness/CoreVideoEdge/$Path" | ConvertFrom-Json)
}

function Assert-EdgeIntegratedCandidate([string]$Commit, [string]$ReleaseId) {
  $localTag = git tag --list $ReleaseId
  if ($LASTEXITCODE -or $localTag) { throw 'Local tag check failed or ID is already used.' }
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
    if (!$analysis -or $analysis.error -or $analysis.warning -or $analysis.results_count -ne 0) {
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
    $count = Invoke-EdgeGitHub api "repos/iamfatness/CoreVideoEdge/$path" --jq 'length'
    if ("$count" -ne '0') { throw 'Open security alerts require review.' }
  }
  foreach ($number in 1..29) {
    $alert = Read-EdgeGitHub "code-scanning/alerts/$number"
    if ($alert.state -ne 'fixed' -or $alert.rule.id -ne 'cpp/integer-multiplication-cast-to-long') {
      throw "Confirm the fix on main for CodeQL alert $number."
    }
  }
  $refs = Read-EdgeGitHub "git/matching-refs/tags/$ReleaseId"
  $releases = Invoke-EdgeGitHub api --paginate "repos/iamfatness/CoreVideoEdge/releases?per_page=100" --jq '.[].tag_name'
  if (($refs | Where-Object ref -eq "refs/tags/$ReleaseId") -or $ReleaseId -in $releases) {
    throw 'Existing tag or release. Stop and review.'
  }
}

# In-memory fixtures only. No signing, credentials, actual approvals, GitHub or tag creation.
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\..\lib\qualification.ps1"
function Assert-QualificationRejected([scriptblock]$Action, [string]$Reason) {
  try { $null = & $Action }
  catch {
    if ($_.Exception.Message.Contains($Reason)) { return }
    throw
  }
  throw "Expected refusal for $Reason"
}
$sha = '0' * 40
$cert = '1' * 40
$id = 'fixture'
$blank = New-EdgeQualificationRecord $sha
if ($blank.gates.Count -ne 28) { throw 'Unexpected number of release gates.' }
$review = $blank | ConvertTo-Json -Depth 6 | ConvertFrom-Json
$review.releaseId = $id
$review.signer = $cert
function Test-FixtureRecord([switch]$Final) {
  Assert-EdgeQualification $review $sha $id $cert -BeforeSigning:(!$Final)
}
Assert-QualificationRejected { Test-FixtureRecord } 'security'
foreach ($gate in Get-EdgeQualificationGates) {
  $row = $review.gates.$gate
  if ($row.status -ne 'untested' -or $row.owner -or $row.evidence -or $row.live) { throw 'Prefilled result.' }
  $row.owner = 'fixture'
  $row.evidence = 'fixture'
  if ($gate -notin 'signatures','publicAssets') { $row.status = 'pass' }
}
foreach ($gate in 'liveZoomPro','fullShow','independentBackup') {
  $row = $review.gates.$gate
  Assert-QualificationRejected { Test-FixtureRecord } "Observed live results required for $gate"
  $row.live = 'true'
  Assert-QualificationRejected { Test-FixtureRecord } "Observed live results required for $gate"
  $row.live = $true
}
Test-FixtureRecord
Assert-QualificationRejected { Test-FixtureRecord -Final } 'signatures'
$review.gates.signatures.status = 'pass'
Assert-QualificationRejected { Test-FixtureRecord -Final } 'publicAssets'
$review.gates.publicAssets.status = 'pass'
Test-FixtureRecord -Final
foreach ($gate in Get-EdgeQualificationGates) {
  $row = $review.gates.$gate
  $row.status = @('pass')
  Assert-QualificationRejected { Test-FixtureRecord -Final } "evidence for $gate"
  $row.status = 'pass'
  $row.evidence = ' '
  Assert-QualificationRejected { Test-FixtureRecord -Final } "evidence for $gate"
  $row.evidence = 'fixture'
  $row.commit = '2' * 40
  Assert-QualificationRejected { Test-FixtureRecord -Final } "evidence for $gate"
  $row.commit = $sha
}
Assert-QualificationRejected { Assert-EdgeQualification $review $sha 'other' $cert } 'identity mismatch'

# Stub the two read APIs in this test's script scope. git tag --list is read-only.
function Read-EdgeGitHub([string]$Path) {
  switch -Wildcard ($Path) {
    'commits/main' { return @{sha=$sha} }
    'commits/*/check-runs*' {
      return @{check_runs=@(foreach ($name in 'windows','miniaudio','Analyze (c-cpp)','Analyze (csharp)','Analyze (javascript-typescript)') {
        @{name=$name; app=@{slug='github-actions'}; conclusion='success'}
      })}
    }
    'code-scanning/analyses*' {
      foreach ($language in 'c-cpp','csharp','javascript-typescript') {
        @{commit_sha=$sha; category="/language:$language"; tool=@{name='CodeQL'}; results_count=0; warning=$warningText}
      }
      return
    }
    'code-scanning/alerts/*' {
      $state = if ($Path -eq "code-scanning/alerts/$unfixed") { 'open' } else { 'fixed' }
      return @{state=$state; rule=@{id='cpp/integer-multiplication-cast-to-long'}}
    }
    'git/matching-refs/*' { return }
    default { throw 'Unexpected fixture request.' }
  }
}
function Invoke-EdgeGitHub {
  if ($args[0] -ne 'api') { throw 'Expected read only.' }
  if ($args[1] -eq '--paginate') { return $existingRelease }
  if ($args[1] -like '*/alerts?state=open') { return $openCount }
  throw 'Unexpected fixture API.'
}
$warningText = ''
$openCount = 0
$unfixed = 0
$existingRelease = ''
$fixtureId = 'local-fixture-' + [guid]::NewGuid().ToString('N')
Assert-EdgeIntegratedCandidate $sha $fixtureId
$warningText = 'incomplete coverage'
Assert-QualificationRejected { Assert-EdgeIntegratedCandidate $sha $fixtureId } 'Integrated CodeQL'
$warningText = ''
$openCount = 1
Assert-QualificationRejected { Assert-EdgeIntegratedCandidate $sha $fixtureId } 'Open security alerts'
$openCount = 0
$unfixed = 29
Assert-QualificationRejected { Assert-EdgeIntegratedCandidate $sha $fixtureId } 'alert 29'
$unfixed = 0
$existingRelease = $fixtureId
Assert-QualificationRejected { Assert-EdgeIntegratedCandidate $sha $fixtureId } 'Existing tag or release'
Write-Host 'Qualification fixtures passed. No real gate was updated.'

# Windows x64 test beta checklist

**Hold publication until the [qualification log](RECORDING-PROGRESS.md) and private evidence agree.** Only the release owner runs the release script on a trusted local workstation. No CI job holds the test key or private SDK. The approved signing route is a self-signed test beta. Windows can warn about the publisher. Never import a root certificate to make this pass.

## Before selecting a beta ID

1. Verify the integrated commit on main. Check the targeted miniaudio regression, each Windows CI step and the actual C++, C# and JavaScript CodeQL analyses on that commit. Confirm alerts 1–29 are fixed and review all remaining security results. A zero PR result cannot close a main alert.
2. Use a clean local trial from that commit on a disposable Windows x64 machine. Verify runtime redistribution rights, current runtime patches and the SDK bin inventory. Verify executable identities, test the previous verified installer, clean install, locked upgrade refusal, upgrade, settings and recording preservation, rollback into a new empty directory and uninstall. Exercise the installed fake engine and desktop. Keep new incomplete sessions isolated from older versions. The hosted SDK-free fixtures check installer behavior only.
3. Complete the recording, interruption, recovery, load, hour, authorized full-show Zoom and actual Pro receiver checks. Use the [paired slate worksheet](PAIRED-SLATES.md) to compare actual media. Record the agreed drift limits, exact profile, independent recording, editorial import, diagnostics policy, exceptions and separate engineering and production decisions privately. Stop if any gate fails or evidence is missing.
4. Only after approval choose an unused test-beta-YYYY-MM-DD-sha7 identifier. Check local tags, remote tags, published releases and drafts. Build from the exact clean commit with the explicit signing option in the [README](../README.md). Never reuse a failed ID.

## Prepare the private record

On the clean integrated commit, use PowerShell 7 and a private directory outside the checkout. To start a new record, set `$privateEvidencePath` to a new file in that directory. This command refuses to overwrite an existing record.

```powershell
. ./scripts/lib/qualification.ps1
New-EdgeQualificationRecord (git rev-parse HEAD) | ConvertTo-Json -Depth 6 |
  Out-File -LiteralPath $privateEvidencePath -NoClobber -Encoding utf8NoBOM
```

All gates start untested. Leave the release ID blank until the trial, live gates and approvals pass. Then enter the unused ID and independently checked signer. Pass `-Evidence $privateEvidencePath` to the packaging command. Before signing, the script checks the integrated GitHub results and each gate except `signatures` and `publicAssets`. Use the disposable trial results for installation checks at this stage. No certificate can substitute for a witnessed live rehearsal.

Preserve the trial evidence. Add signed retest results, approvals for distribution, final hashes and public notes before publication. The release command requires all 28 gates, including both outstanding artifact checks, and repeats the GitHub checks.

## Verify signed files

Use a fresh disposable Windows x64 snapshot. Verify the expected signer independently of the manifest. Hash the installer, ZIP and manifest. Verify the final installer and all seven Edge binaries in the ZIP and installed directory, plus the installed uninstaller. The archive itself is covered by its SHA-256 file. Check file counts and hashes against the reviewed manifest. Repeat installation, launch, recording, upgrade, rollback, locked-file and uninstall gates on the signed candidate. Compare to the earlier trial and repeat affected qualification if any functional difference appears. A changed commit invalidates the approvals.

On the disposable profile, after each installation run `./scripts/test-installed-edge.ps1 -ManifestSha256 $reviewedHash -Signer $reviewedThumbprint` from the trusted scripts checkout. For an unsigned development trial use `-LocalTrial` in place of the signer argument. Supply the independently checked hash of the external manifest. The script validates registration, shortcut, file list, signatures when required, node version, synthetic state response, clean exit and headless render. It does not replace interactive launch, upgrade, rollback or recording tests.

Keep the reviewed public notes separate from the private evidence. Include the release ID, full commit, uppercase signer thumbprint, the words “self-signed test beta”, the “Known limitations” heading, actual tested configurations, restore procedure, independent backup requirement and external media-tool requirements. Review all six public files and notes for private information. Do not attach logs, recordings, local paths, private evidence or SDK archives.

## Private evidence format

Store the evidence JSON outside version control. Use actual measurements and owner confirmations. The script checks required fields and hashes. The release owner verifies their substance.

| Field | Required value |
| --- | --- |
| commit, releaseId, signer | Full tested SHA, chosen tag and independently checked local certificate thumbprint |
| notesSha256 | SHA-256 of the exact public notes file |
| assets | Object keyed by the six exact filenames returned by Get-EdgeAssetNames. Each value is the reviewed file's SHA-256, including the hashes of the sidecar files. |
| gates | Object keyed by every gate below. Each value contains status, commit, owner and evidence. Use a private evidence reference with measured results and a date. A signed-off row uses status `pass`. |
| gates.liveZoomPro.live, gates.fullShow.live, gates.independentBackup.live | Boolean true only after witnessing the actual rehearsal and backup |

Required gate names are `security`, `windowsCI`, `writerFaults`, `volumeFaults`, `recovery`, `identity`, `comms`, `preflight`, `sync`, `cycles`, `hour`, `fullLoad`, `ndi`, `srt`, `liveZoomPro`, `fullShow`, `independentBackup`, `editorial`, `redaction`, `redistribution`, `install`, `upgrade`, `rollback`, `uninstall`, `signatures`, `publicAssets`, `productionApproval` and `engineeringApproval`.

## Publish and verify

Run from PowerShell 7 in a clean checkout. Set the three variables below to reviewed values. The default invocation reads GitHub state and unpacks a fresh verification copy locally.

```powershell
$params = @{ ReleaseId = $id; Evidence = $privateEvidencePath; PublicNotes = $publicNotesPath }
./scripts/test-beta-release.ps1 @params
```

Only the authorized release owner may add `-Publish`. That action creates the lightweight tag at the tested SHA and a GitHub prerelease with three files and their three SHA-256 sidecars. The script verifies the tag, release flags and notes, downloads each public URL without credentials and compares bytes, extracted payload hashes and signatures. Record the URL and hashes privately.

Use `-VerifyRemote` to repeat the download checks for an existing release. If creation or verification fails, stop distribution, preserve evidence and inspect tags and releases before taking any further action. Never overwrite a tag or asset to hide a failed attempt. Close active takes safely and return operators to the previous verified installer.

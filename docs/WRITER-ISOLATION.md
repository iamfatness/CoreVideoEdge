# Writer isolation experiment

**Decision for implementation** · Use a supervised process per armed ISO. Keep session coordination, output and storage operations asynchronous. Recheck overhead and all fault deadlines after integration. The experiment below used the SDK-free lab. The standard Windows node now uses the same process boundary without the fault controls.

## Reproduce on Windows x64

Use a developer PC with Media Foundation, Node 24 and FFmpeg/FFprobe. Run from the repository root. Allow disk space for disposable synthetic media and run one experiment at a time.

```powershell
./scripts/build-stall-lab.ps1
./scripts/build-stall-lab.ps1 -Isolated
foreach ($seconds in 10,65) {
  foreach ($stage in 'open','video','audio','finalize','sink','disk','pipe') {
    node scripts/stall-lab.mjs $stage $seconds
    if ($LASTEXITCODE) { throw "Incomplete measurement for $stage" }
  }
}
node scripts/stall-lab.mjs baseline 65
node scripts/stall-lab.mjs baseline 65 --isolated
foreach ($stage in 'open','video','audio','finalize','sink') {
  node scripts/stall-lab.mjs $stage 65 --isolated
  if ($LASTEXITCODE) { throw "Incomplete measurement for $stage" }
}
# 800 ms write stall the ISO write queue must absorb with no loss
foreach ($stage in 'video','audio') {
  node scripts/stall-lab.mjs $stage ride --isolated --sources=3
  if ($LASTEXITCODE) { throw "Write queue lost media at $stage" }
}
```

The normal build excludes fault code. The separate executable requires `--fake`, rejects `--engine` and runs under an external timer. Each run has a private directory under `build/{stall-lab,isolated-lab}/runs`. Read `trace.json` for monotonic command intervals, state frame counts, per-process private memory samples, worker events, ring loss, decoder status and endpoint durations. A completed measurement can demonstrate a failed gate. Memory samples cover the node, with isolated writer peaks reported separately. Exclude the synthetic generator, decoder and monitoring process from this comparison. Keep these files local.

## Evidence on 21 December 2026

Three synthetic 1080p30 slots, with S2 blocked. The in-process run uses the writer at `1052ef9` plus the fault seam. The prototype includes the `f831933` preview and constant-rate fixes. Both tests use source timing. A state request follows start by 500 ms and another follows stop by 250 ms. For the stdout test the reader pauses with 128 outstanding snapshots and a queued stop. Times below are command round trips in milliseconds. The first pair measures start for open and disk, otherwise stop.

| Stage | 10 s command | 65 s command | Observed effect in the 65 s case |
|---|---:|---:|---|
| S2 open | 10,668 | 65,786 | State blocked 65,286 ms. |
| S2 video write | 8,579 | 67,137 | S2 lost 1,946 frames and ran to 67.05 s. S1 and S3 ended near 3.51 s. |
| S2 audio write | 8,571 | 63,679 | S2 lost 1,946 video frames and extended to 67.05 s. |
| S2 before finalization | 10,043 | 65,039 | State blocked 64,789 ms. |
| S2 downstream stream | 10,040 | 65,311 | Actual sink writer Finalize took 65,062 ms. |
| Volume probe | 10,694 | 65,761 | State blocked 65,260 ms. |
| Unread stdout | 10,100 | 65,103 | All three files extended to about 68.56 s. |

Healthy files decoded in all 14 runs. Open, video, audio, finalize and volume tests sleep at the call boundary. The downstream test instead delays a write or flush in a delegating IMFByteStream while the real fragmented MP4 sink is finalizing. It exercises an actual Media Foundation wait with a synthetic downstream delay. It does not simulate physical power failure.

Two seconds into both downstream waits the watchdog opened the actual writer thread and requested CancelSynchronousIo. Windows returned ERROR_NOT_FOUND (1168). Finalize returned S_OK after 10,000 and 65,062 ms respectively. A later successful return can still violate the shutdown deadline. This matches the documented scope of [CancelSynchronousIo](https://learn.microsoft.com/en-us/windows/win32/api/ioapiset/nf-ioapiset-cancelsynchronousio) and the [sink writer completion contract](https://learn.microsoft.com/en-us/windows/win32/api/mfreadwrite/nf-mfreadwrite-imfsinkwriter-finalize). There is no demonstrated bound for every in-process path.

## Prototype and limits

Use anonymous, versioned fixed-size shared memory with a single explicitly inherited mapping. Assign a kill-on-close private job at process creation. Pass a minimal environment. The worker reads the existing per-slot rings directly and owns the writer and MF lifetime. Broadcast a shared monotonic epoch and one stop timestamp. Observe progress at the end of each drain even when the source is silent. A blocked helper cannot hold a parent lock. On timeout, fail that slot, terminate only its job and check process exit. Never equate requesting termination with confirmed release.

In an initial isolated 65 s downstream delay, S1 and S3 closed 74 ms after stop and decoded to 3.54 s. S2 was marked failed at 30 s. Its partial file decoded to 3.07 s. With a video stall the affected file decoded to 1.02 s while the other two reached 3.52 s. Partial duration is evidence for a recovery attempt only.

The repeated isolated 65 s tests refused a partial start at 30.57 s on blocked open and returned failed stops in 28.54–30.05 s on video, audio, finalize and sink stalls. Healthy siblings decoded in each case. Terminal stop latency includes the time spent waiting before escalation. This exercise did not verify independent release on real storage failure.

The prototype deliberately keeps the old synchronous controller for comparison. The state request behind stop still waited 29.78 s in the downstream test. Before promotion require asynchronous command and volume handling, independent shutdown supervision, a take generation on events, open cancellation and a journal that preserves incomplete artifacts. Require confirmation of release before reusing resources. Measure actual worker and GPU load on the deployment host and repeat with relay and Comms. Do not distribute either lab executable.

## Eight-writer comparison

Single 65 s synthetic 1080p30 runs on the Windows 11 host in the [qualification log](RECORDING-PROGRESS.md). All eight slots used hardware encoding in each run. All 16 files decoded, with zero reported video loss, encoder drops or lost audio packets.

| Measurement | In process | Isolated |
|---|---:|---:|
| Start command | 1,043 ms | 3,697 ms |
| Stop command | 208 ms | 165 ms |
| Node peak private bytes | 735.6 MiB | 6.8 MiB |
| Sum of eight helper peaks | N/A | 1,048.7 MiB |
| Worst observed ring drain | 7.0 ms | 6.8 ms |
| Worst observed gap | 11.2 ms | 11.9 ms |
| Video endpoint spread | 3.8 ms | 2.3 ms |

The sum of sampled peaks is a conservative comparison, not a simultaneous measurement. In-process drain and gap maxima came from 93 periodic diagnostic lines. Isolated maxima cover each worker's lifetime. Plan for extra memory and parallelize open behind the all-ready barrier. The isolated start blocked an unrelated state request for 3,198 ms. Keep the controller deadline gate open.

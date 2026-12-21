# CoreVideo Edge recording review

## Decision for the Windows beta, 21 December 2026
Use this build for a supervised rehearsal. Keep an independent backup recording for a live show. A short synthetic run proves that this machine can produce playable files at the tested load. Long Zoom sessions, simultaneous relay and recording, and a stalled storage device still need direct evidence.

Reviewed [main at 2193395](https://github.com/iamfatness/CoreVideoEdge/tree/21933952e90f993b956d80f9b543d0e82ea5175d) and the local changes on `codex/security-recording-review`. The tests below used Windows x64, Release, Zoom Meeting SDK 7.1.5.43953 for the real engine build, the fake engine for media, Media Foundation for encoding and FFmpeg/FFprobe for playback checks.

## Where a take can fail

| Boundary | What works today | What to watch |
|---|---|---|
| [Avalonia app and node client](../app/CoreVideoEdge.Core/EdgeNodeClient.cs) | The UI sends JSON lines, reads state and uses read-only previews. Encoding runs outside the UI. | The app owns the node. Closing stdin ends the take. Shutdown can kill the process tree after 20 seconds while a command has a 90-second timeout. |
| [Node controller](../native/src/edge/EdgeController.cpp) and [engine supervisor](../native/src/edge/EngineSupervisor.cpp) | One controller serializes routing and protects armed slots. The Zoom SDK runs in a child process. Room moves preserve the take. | A fatal engine exit stops the take. Slow file opens, finalization and synchronous state output can stall commands and health updates. A healthy preview alone says nothing about disk progress. |
| [Video ring](../native/zoom-engine/shared/iso-video-ring.h) and [recorder](../native/src/edge/IsoSourceRecorder.cpp) | Per-source threads read four video frames of history plus isolated audio, separately from previews and feeds. The shared epoch aligns files. Silence and held images keep tracks moving. | Four frames cover about 133 ms at 30 fps or 67 ms at 60 fps. An encoder or disk stall on the same thread can overrun this window. Audio timing depends on the read time of each batch. Log the worst drain gap and lost packets. |
| [Writer](../native/src/edge/IsoMp4Writer.cpp) and [session](../native/src/edge/IsoSession.cpp) | All requested files open before the shared start. Fragmented MP4 limits tail loss. Hardware can fall back to software. Finalization runs in parallel. | The two-second drain bounds polling only. The actual Media Foundation finalization call and thread joins can still block. Software fallback can exhaust CPU. A nonempty file does not prove usable pictures or speech. |
| [Relay](../native/src/edge/FeedSender.cpp) and [Comms](../native/zoom-engine/engine/engine-comms.cpp) | Independent feed workers and separate preview reads keep these consumers off the ISO writer thread. | SRT encoding, NDI, disk and Zoom share machine resources. Test the exact production combination. Confirm reception in Pro and check talkback isolation in the recorded audio. |

**Storage planning.** Eight default streams at 18 Mbps video and 192 kbps audio each require about 18.2 MB/s or 65.5 GB/hour before overhead. A two-hour show needs about 131 GB. Plan at least 164 GB for that show with a proposed 25% margin, plus any other outputs. Measure sustained writes on the intended volume. A ten-minute start threshold alone cannot protect a two-hour take.

## Changes and evidence

- [GitHub code scanning](https://github.com/iamfatness/CoreVideoEdge/security/code-scanning) reported 29 high-severity warnings (#1–29) under [one CodeQL rule](https://codeql.github.com/codeql-query-help/cpp/cpp-integer-multiplication-cast-to-long/). All map to the vendored miniaudio 0.11.21 header at the reviewed revision. No open Dependabot or secret scanning alerts or repository advisories were returned. These checks do not establish the safety of every bundled native library.
- The [vendor notes](../native/zoom-engine/engine/comms/PORTED.md) document the patch. A regression test reproduced a large stereo PCM request being treated as one frame. The patched ring clamps acquisitions to available space and rejects unrepresentable sizes, commits and seeks. Normal writes still work. The real mic chain built, and MSVC also parsed the header with optional features enabled. Edge disables the decoder, generator, engine and graph features. No remote path from Zoom to the oversized request was established. GitHub must rescan the change before the alerts can be considered closed.
- The app and tests moved to .NET 10 LTS. Microsoft lists .NET 9 as out of support. [Microsoft support policy](https://dotnet.microsoft.com/en-us/platform/support/policy/dotnet-core). A self-contained 10.0.16 Windows publish rendered Routing. NuGet reported no known vulnerable direct or transitive packages. The installer was not installed or signed.
- [Control API](PROTOCOL.md) and UI now refuse new takes while raw media is unavailable or the node is moving rooms. A running take still survives a room move. A name collision prevents automatic reassignment of an affected held slot to a different Zoom ID. A unique display name remains a heuristic. Avoid duplicate names and verify identities after reconnects.
- Recording warnings now cover packet loss, missing camera frames and changing free space. The final manifest requires every ISO to finalize with positive size. A failed manifest write makes the stop result fail even if the files survived. Review stream warnings and play the files before handoff.
- A four-second 30 fps stall case produced 121 frames on the baseline. It now produces exactly 120 by both writer count and packet count. Preview rate measurements now use intervals between successful reads. The simulator uses a flash long enough to survive downsampling. The validator checks for a full-frame flash so a bright gradient cannot impersonate a clap.

## Repeatable checks

Run [the build](../scripts/build.ps1) with the SDK path from the [README](../README.md), then use `node scripts/validate-edge-iso.mjs` with each argument set below. Use an isolated scratch output directory with `--out`. The last two tests deliberately fault only the simulator. The suite passed 120 native and 195 .NET tests.

| Arguments | Observed result |
|---|---|
| `--sources 8 --seconds 60 --silent 3` | Eight hardware-encoded 1080p files. No recorded frame loss, encoder drops or audio packet loss. Three passing runs measured 10.2–25.3 ms worst A/V skew and 2.9–7.5 ms first-flash spread. The last run recorded 1,800 frames per guest with identical file durations. |
| `--sources 3 --seconds 25 --room-move` | Recording continued through the simulated move. Three files finalized. Worst paired skew 28.9 ms. |
| `--sources 4 --seconds 15 --format 720/30 --fps 60` | Four constant-rate files passed after correcting the test flash and preview sampling. Worst paired skew 9.0 ms. |
| `--sources 2 --seconds 10 --fail-manifest` | Blocked final metadata write. Both MP4s decoded, the stop response reported failure and the original incomplete manifest remained. |
| `--sources 3 --seconds 16 --crash-node` | Terminated the test node mid-take. Every file decoded with 15.36 seconds of both tracks. The manifest remained incomplete. The three-second test allowance is a proposed release threshold. This test does not simulate loss of power or storage write caches. |

## Prioritized feature work

The [recording reliability specification](superpowers/specs/2026-12-21-recording-reliability-design.md)
defines the proposed behavior and acceptance criteria. The [implementation plan](superpowers/plans/2026-12-21-recording-reliability.md)
orders the work and lists tests, dependencies and release decisions. Its capacity
example adds a finalization reserve to the planning margin above.

| Priority | Change | Acceptance test |
|---|---|---|
| P0 | **Recovery on launch.** Journal start, slot identity, last advancing media time and stop reason. Find unfinished takes, verify each track and offer recovery to a new file. Preserve originals. | Interrupt at start, mid-take and during stop. Every partial take is visible. Recoverable files decode, and the report quantifies missing time per ISO. |
| P0 | **Responsive stop and failure isolation.** Split stopping from the controller loop, publish progress per writer, align UI shutdown with drain state and add a watchdog for stalled writes. | Stall one writer. The operator still sees status, healthy files close, the failed file is identified and no success message hides the fault. |
| P0 | **Preflight for the planned show.** Add planned duration, a timed write and encode rehearsal, explicit fallback warnings and a configurable disk reserve. Show actual input resolution, last persisted media time and projected remaining minutes per take. | Test at full planned load, force software fallback and simulate exhaustion on a disposable volume. Warn before the reserve is crossed. Verify a controlled stop can finish. Agree on automatic stop policy before enabling it. |
| P0 | **Participant identity and source continuity.** Prefer a verified meeting identity where available. Provide an explicit operator confirmation when IDs change, with a timestamped gap and reassignment history. | Two guests share a name, one leaves, another renames, and both move rooms. A labeled clap and isolated tone must stay with the intended guest. |
| P1 | **Independent backup and handoff.** Support a second recorder or verified copy on separate storage, a post-take media report, checksums, slate markers and a cross-node sync reference. | Compare first and last claps across Edge and Pro, remove one destination during a test, and import verified files into the editor. |
| P1 | **Release automation.** Add Windows CI with fake-engine tests, a hardware rehearsal lane, signed installers, dependency inventory and redacted support bundles. | Gate each release on test results, GitHub alert review, staged install and uninstall, and a bundle that excludes tokens, meeting links and passphrases. |

## Before relying on a live recording

1. Record the exact build, Windows version, GPU and driver, volume, Zoom account role, participant count, network and Pro receiver versions. Use the intended release package and a meeting with consent to record.
2. Rehearse for at least an hour and again for the planned show length. Run all required ISOs, previews, Comms and the actual NDI or SRT route. Verify picture and sound at the receiver. Use a distinct visual slate and isolated speech or tone per guest at start, middle and end.
3. Exercise mute, long silence, camera off, same-name guests, leave and rejoin, breakout moves, lost recording permission, receiver disconnect and control app closure. Test low disk, slow storage and encoder contention separately in a disposable environment. Record the expected interruption for each test.
4. Require zero unexplained loss or drops, no swapped sources, no sustained memory growth, no hidden stalls, and all expected tracks decodable. For synthetic runs require A/V skew at most 45 ms, first-flash spread at most 40 ms, track duration difference below 100 ms and file end spread below 200 ms. Measure drift over the full live show against the production sync requirement.
5. Save the manifest, sanitized node log, resource traces, receiver evidence and playback results. Any missing file, unexplained warning, unverified backup or failed recovery drill blocks use as the sole recorder.

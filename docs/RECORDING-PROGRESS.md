# Windows recording qualification log

[Plan and exit criteria](superpowers/plans/2026-12-21-recording-reliability.md) · [Requirements](superpowers/specs/2026-12-21-recording-reliability-design.md) · [Original review](RECORDING-REVIEW.md)

**Release held.** The owner selected the local CoreVideo self-signed certificate for a clearly labeled test beta. Verify the signer and disclose the trust limitation. No certificate distribution, live qualification, production approval or release is implied.

| Change | Evidence and next gate |
|---|---|
| 01 · CI and security | Hosted and local evidence below. Verify coverage and recheck all alerts after integration. |
| 02 · Writer stalls | [Stall results and isolation prototype](WRITER-ISOLATION.md). Original in-process controller failed R1. See 03 and 04. |
| 03 · Coordinator | Controller and desktop integrated. See local results below. Recheck emergency exit. |
| 04 · Containment | Windows writer jobs, release checks and progress implemented. See the matrix below. Whole-volume and relay stalls remain open. |
| 05 · Journal | Local journal, reader, four crash windows and repeat scans passed. Physical disconnect drill pending. |
| 06 · Recovery | Synthetic jobs verified locally. Physical drive removal and operator acceptance pending. |
| 07 · Identity and Comms | Manual confirmation and synthetic checks below. Live recipient and room checks remain open. |
| 08 · Capacity | Quick write, planned duration, reserve and growth estimates tested. Timed storage and two-source generated load tested. Deployment profile, driver changes and physical volume faults pending. |
| 09 · Combined load | Streaming slate checks below. Short concurrent tests below. Full-load and long-run gates remain open. |
| 10 · Handoff | Local copy and retry evidence below. Independent recorder, secondary drive fault and editorial acceptance pending. |
| 11 · Distribution | Opt-in preview and archive tested. Local package and test signing probes below. Signed payload, upgrade, rollback and clean-machine verification remain open. |
| 12 · Release | Pending full-show profile, authorized live Zoom with Pro receivers, sign-offs and artifact verification. |

## 01 · Local baseline comparison on 21 December 2026

Windows 11 x64 build 26300, i7-14700K, 32 GB RAM, RTX 4090 driver 32.0.16.2147. Release build at `2707531`, SDK 7.1.5.43953, .NET SDK 10.0.300, Node 24 and FFmpeg/FFprobe 8.1.1. The updated validator used synthetic media only. Keep per-run scratch evidence private.

- 120 native and 195 managed tests passed. NuGet restore with all dependency audit warnings NU1900–NU1904 promoted to errors passed.
- A second clean SDK-free build passed the same suites and the single-source CI smoke with 7.1 ms worst paired skew.
- Six harness tests passed, including unexpected child exit and a hung command. With FFprobe absent the validator reported ENOENT and exited 2 before joining.
- The five baseline commands in the plan passed. Failed manifest replacement returned an error. Three interrupted ISOs yielded 15.36 s each from a 16 s run. Worst paired clap skew was 28.1 ms with room moves, 3.3 ms at 720p30 converted from 60 fps and 35.5 ms at eight 1080p30 sources for 60 s with three silent. The eight files ended together and the first detected claps spanned 2.0 ms. These short runs do not qualify a show.

### CI follow-up

A parallel local smoke exposed interference from an older node sweeping a different process's previews. Give synthetic nodes independent local data roots and only sweep stale PID directories in the default preview location. The same smoke measured 301 frames in 10.04 s at 30 fps, with a stretched 40 ms final frame. Round a constant-rate stop up to the next whole frame and pad audio to match. Preserve exact stops already on the grid. Both 30 and 60 fps off-grid tests are required.

### CodeQL inventory

On [PR #8 at 1052ef9](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50838618854), GitHub reported zero results for C/C++, C# and JavaScript/TypeScript. C++ analysis 2454589891 used no-build extraction. The downloaded report omitted a per-file inventory, so coverage of the header remains unconfirmed. The original 29 alerts remain open on main.

The [first Windows run](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50838626605) passed the native suite but Server 2022 denied deletion of a mapped preview in one managed test. The publisher now invalidates and renames a retired mapping before removal. Both suites exercise reuse while the old reader is still mapped. The [second Windows run at f831933](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50840497398) passed 122 native, 195 managed and six harness tests, NuGet audit and 720p30 smoke (7.2 ms worst skew). [CodeQL](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50840488344) again returned zero results in all three languages. Verify again after integration.

[The targeted check on 1102bbe](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50877667913/job/157040732213) verified the exact header bytes in two separate CodeQL 2.27.7 C++ source archives. The original matched all 29 line and column pairs below. The same query on the candidate returned zero. The hosted Windows job passed both recording cases (13.9 and 14.8 ms worst skew), installer fixtures and relay stall. [PR CodeQL](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50877657998) passed all three languages. Recheck the official state on main after integration.

All 29 findings on `main` at `2193395` were open at review. Each row maps the original line and column in `native/zoom-engine/third_party/miniaudio/miniaudio.h` to the edited lines in `2a43779`. Rows 20 and 21 cover separate expressions. This is source reconciliation only. Verify C++ extraction and each alert state after integration. Never dismiss an alert to satisfy this list.

| Alert | Original line, column | Edited line(s) |
|---|---|---|
| #1 | 80073, 23 | 80080–80083 |
| #2 | 74293, 75 | 74302 |
| #3 | 74296, 92 | 74305 |
| #4 | 74304, 67 | 74313 |
| #5 | 72868, 44 | 72877 |
| #6 | 71993, 38 | 72002 |
| #7 | 71997, 38 | 72006 |
| #8 | 66937, 75 | 66946 |
| #9 | 66944, 75 | 66953 |
| #10 | 66855, 75 | 66864 |
| #11 | 66862, 75 | 66871 |
| #12 | 66736, 75 | 66745 |
| #13 | 66743, 75 | 66752 |
| #14 | 56789, 39 | 56798 |
| #15 | 56780, 38 | 56789 |
| #16 | 56771, 41 | 56780 |
| #17 | 56754, 19 | 56763 |
| #18 | 56742, 40 | 56751 |
| #19 | 56725, 19 | 56734 |
| #20 | 56668, 28 | 56677 |
| #21 | 56668, 71 | 56677 |
| #22 | 41948, 45 | 41952–41956 |
| #23 | 31494, 70 | 31494 |
| #24 | 31546, 71 | 31546 |
| #25 | 31319, 32 | 31319 |
| #26 | 31332, 32 | 31332 |
| #27 | 27779, 57 | 27779 |
| #28 | 27831, 26 | 27831 |
| #29 | 18835, 87 | 18835 |

## 03 · Responsive control and shutdown

- Windows Release with the real SDK passed 129 native and 197 managed tests. Six pure lifecycle tests cover cancellation, duplicate stops, engine and parent loss, source and manifest failures, stale completions and deferred resource release. A separate Comms test clears held and latched sends while ordinary release still preserves latches.
- The asynchronous session passed all five synthetic checks before the stdout change. Eight 1080p30 sources with three silent had 25.8 ms worst skew, 1.7 ms first-clap spread and 21 ms end spread. Recheck the integrated node after worker changes.
- A temporary managed driver using the actual client DLL recorded one synthetic ISO with the prior SDK-free client and new node, new client and prior node, and new client and new node. The last case closed during capture. All three returned finalized status and decoded both tracks. The prior binaries were built from the working tree for `f831933`. This exercises protocol compatibility only. Live operator and accessibility checks remain open.
- The lab cancelled opening and joined duplicate stops. A real Finalize with a delayed downstream write returned a failed stop around 30 s while state continued to answer within 1 s. An unread 10 s stdout pipe left file durations near the intended 3.5 s. A 10 s volume probe did not delay a state reply. These lab checks use the helper prototype. Production deadline qualification remains open.

### Desktop input handling

The node already bounded stdout but the client still wrote stdin on its caller's thread. A full OS pipe could prevent the operator from reaching the emergency controls. The desktop now uses a dedicated ordered writer with a bounded queue, one reserved take-specific stop and an expiry for stale commands. A release at saturation requests latch, key and tone shutdown before new work. The managed suite passed 212 tests, including a held pipe, close with a start waiting, expired key and start, and a saturated release retaining the requested stop. An already blocked OS write still depends on the reader or a broken pipe.

The new client shutdown lab exposed two sharing violations reading S2 immediately after emergency exit. A node exit and a missing take lease cannot establish writer release. Discovery now skips a whole take when media still has a conflicting writer. Copy jobs keep their own independent checks. A fixture reproduced and released that lock, with all 150 native tests passing. The isolated lab then confirmed a two-source normal close in 155 ms. It forced an exit after one writer finalized while the second was blocked, bounded the wait for readable originals to ten seconds (observed 21 ms including hashing), found the incomplete take on two restarts and compared all original hashes. This exercises the managed client, not the dialog or live Zoom.

## 04 · Isolated writers

The standard Windows build uses a private job and fixed-size, versioned unnamed mapping per slot. Each helper inherits only its mapping and an allowlist of environment settings. Opening runs concurrently under a shared start barrier. Recovery and handoff must treat file size as an observation only. Packaging requires the helper and rejects lab binaries.

The first production-path synthetic comparison passed 720p30 smoke, eight 1080p30 sources with three silent (30.1 ms worst skew, 2.2 ms first-clap spread, zero end spread), a 16 s interruption (three decodable 15.42 s files), room move and failed-manifest cases. This predates the growth probe and duplicate-request refinements. Current local build passes 129 native and 198 managed tests.

Run `node scripts/stall-lab.mjs video 65 --isolated --continue --sources=8` to keep capturing through a timeout. Repeat at two sources. In both runs S2 warned and failed, all remaining slots advanced and healthy files decoded without reported loss. The hardware refusal case at both counts fell back to software on S2. Keep relay stalls, real volume failures and integration retests open.

The hosted [Windows job](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50846700743) and [three CodeQL languages](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50846688262) passed on 86e4252. At two and eight slots the isolated lab passed blocked audio, open, finalize, downstream write, ten-second disk and unread stdout checks. Both source counts refused a stale ID and answered duplicate starts and stops without starting during cancellation.

### Write queue (Pro #1702), 1 January 2027

Each ISO worker now reads its rings on one thread and writes Media Foundation on another, through a queue of one second plus one picture at the capture rate (`IsoWriteQueue.h`). Before, a `WriteSample` block longer than the engine's 4-frame ring lost frames. `node scripts/stall-lab.mjs video ride --isolated --sources=3` (and `audio ride`) blocks S2's writer for 800 ms. On the previous recorder both stalls lost 20 S2 frames with an 802 ms worst drain. With the queue both lost and dropped nothing, worst drain 2.2 ms, all three files decoded at the same length (3.51-3.53 s). The stalled worker's peak private memory rose from 134 MB to 191 MB. `video 65 --isolated --continue --sources=3` still failed S2 at the 30 s watchdog while S1 and S3 reached 34.8 s; S2 reported 870 dropped pictures and 2,606 lost audio packets (queue full, then written as silence). Synthetic 720p30 smoke, room move and eight 1080p30 sources passed. The ride drill is fake-only; it does not reproduce a real 8-ISO encoder stall.

### Automatic SRT keeps the GPU for ISOs (issue #14), 1 January 2027

Measured on an i7-14700K with an RTX 4090 and the fake engine, eight sources at 1080p30, sampling Edge's own processes every 5 s. Eight ISOs alone used 5.7% of machine CPU and 1.0 GB private memory, all on the hardware encoder. With eight automatic SRT feeds on NVENC for 10 minutes, Edge used 20% CPU and 8.1 GB, and four of the eight ISOs opened the software encoder. The GPU encoder was 45% busy, so the sessions ran out, not the capacity. A software ISO peaked at about 740 MB against 145 MB in hardware, and an NVENC FFmpeg used about 595 MB against 218 MB for libx264. No frames or audio were lost. Automatic SRT now uses libx264 while hardware ISOs are armed. The same eight-plus-eight load for 3 minutes used 23% CPU and 2.8 GB with all eight ISOs on hardware and 14.7 ms worst paired skew. A two-source drill confirmed NVENC with no ISO armed, libx264 after arming one, no change during the take and NVENC again after disarming between takes. These are synthetic loopback results on one GPU; other GeForce drivers allow a different number of sessions.

### Relay isolation

The first relay implementation deferred teardown but still needed the vendor call to return before node exit. Use a separate Windows job per routed sender with a credential-limited environment, a fixed status channel and independent progress deadline. Failed termination quarantines the slot until restart. The isolated writer and relay now share the handle and job launch code. Recheck startup, forced exit, receiver failure, healthy media and resource use. The lab uses a simulated sink and cannot establish actual network behavior.

[Windows at dfe8690](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50867937868) passed a blocked S2 relay with state replies in 1 ms, recording stop in 78 ms, both independent 11.48 s files decoded without reported loss and feeds cleared in 563 ms. The 720p30 file check measured 40.6 ms worst skew across five pairs. A CPU SRT reconnect reported 156,960 discarded audio frames including the deliberate interruption and 17.4 ms worst file skew. The local SDK build passed 149 native and 209 managed tests. [PR CodeQL](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50867924059) returned zero results for all three languages. The C++ log counted 85 indexed headers without naming them. Main still reported 29 open alerts, with no open Dependabot or secret scanning alerts and no repository advisories.

## 05 · Take registration and durable events

- Local SDK build passed 133 native and 198 managed tests. New tests cover exclusive ownership, flush order, registration collisions, retained incomplete entries, oversized events and manifest failure.
- Synthetic three-source interruption after 16 s preserved a registration and a readable journal. All three ISOs decoded for 15.36 s on both tracks. A failed manifest replacement retained the original incomplete file and pending entry. Four 60 fps inputs at 720p30 closed with 8.4 ms worst clap skew.
- A Unicode profile path exposed narrow conversions in configuration and preview startup. The initial run recorded but missed its prefix and previews. A repeat with wide Windows paths passed the configured prefix, preview, journal and decode checks.
- A 65 s injected volume probe stall returned an incomplete start at 30.003 s. A separate 65 s journal stall returned incomplete at 55.002 s after stop, with both healthy files closed within 0.1 s of stop. Both retained the busy lock until the delayed operation returned. At eight slots a 10 s journal delay reported an evidence gap with eight decodable files and no reported loss. Real volume failure, full-show and power interruption drills remain open.

### Delayed journal during the second hour diagnostic

The clean 6f25ea7 two-source 1080p30 hardware diagnostic failed. Both files decoded with 1,800 pairs each, zero missing or extra events, 21.2 ms worst skew, 7.1 ms worst camera spread and 2 ms end spread. Both writers reported zero frame or audio losses. The stop failed, the local index remained pending and event 3,578 was incomplete, while the manifest reported complete. A 2,014 ms checkpoint interval ended at 2,213,173 ms. This build did not record flush timings. Do not infer an exact disk delay or its cause from that interval.

Over 720 resource samples the controller's post-warmup ten-minute private-byte medians rose from 3,801,088 to 3,813,376 bytes then stayed flat. The two writer medians grew 1.7% and 5.5%. Handles remained level or fell. Three successive rising windows triggered review. This run predates the audio placement and heartbeat changes. It does not qualify the deployment profile.

Drain pending events before writing the final manifest. Keep ownership while attempting to correct a failed terminal write. Include the peak journal flush duration and distinguish write failure from a missed flush deadline. Keep the two-second limit and retain the pending registration on either fault.

The SDK build passed 158 native and 212 managed tests. The isolated journal drill measured 10,003 ms at eight slots and 65,008 ms at two. Both kept the local entry, reported an incomplete manifest and journal with matching timings, and decoded all files without reported media loss. During the longer drill both media helpers closed within 54 ms of stop. The command failed at 55,015 ms and rejected a new take until release. These controlled results do not resolve the original storage delay or the sustained resource review.

### Journal queue deadline and sustained measurements

In the retained 6f25ea7 hour, controller private memory increased by 8 KiB at about 1,200 seconds, then 4 KiB near 1,520 seconds and stayed level. The largest persistent S2 step coincided with the checkpoint gap around 2,213 seconds. Both writer minute minima stayed within 40 KiB of their respective values for the last 23 full minutes. Drive-wide five-second write averages around the gap were below 0.13 ms. These averages cannot exclude one slow flush or establish causality. Keep the resource review open.

Previously only individual write time was tested against two seconds. In the two-source isolated journal-queue drill, two synthetic marker writes each took about 1.2 s. The worst update took 2,413 ms from submission through flush. The worst individual write took 1,203 ms and maximum queue time was 1,350 ms. Both markers were recorded in order. The node refused a late marker and retained an incomplete take with two decodable files and no reported loss. A separate 10-second write stall recorded a 10,006 ms update. Keep the queue time when replacing a pending checkpoint and report all three maxima independently.

The validator compares the actual last ten minutes with the first ten minutes after warmup even if a show ends partway through a window. Retain the existing full-window growth checks. A synthetic 65-minute counter series caught a 15% rise previously hidden in the final five minutes. This is a validator test only.

### Discovery and interruption drills

- Hosted [Windows](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50849051454) and [CodeQL](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50849043117) checks passed on the journal writer at 79cb414. The reader build passed 137 native and 199 managed tests locally. The new fixtures cover legacy and orphaned files, torn and corrupt events, version and sequence errors, input size limits, missing and returning directories, temporary manifests, live owners, stale registrations and disabled controls on an older node.
- Build the isolated lab with scripts/build-stall-lab.ps1 -Isolated and run node scripts/recovery-lab.mjs. The fake-only lab interrupted separate children during blocked open, capture, a room transition and blocked finalization. Two fresh node processes per case each discovered one pending take. SHA-256 over each original file was unchanged.
- The regular validator also passed three-source interruption and failed manifest replacement with two restarts apiece. The second node skipped an active owner. The 16 s interrupted files decoded for 15.36 s. No full application recovery or remux acceptance is claimed. Missing directory tests do not qualify a physical drive disconnect.

### Writer ownership after controller exit

At dcab6c4 a synthetic capture interruption returned zero takes on the first scan. Two later fresh processes each found the retained incomplete take with two files. The original assertion did not record lock state. A repeat drill observed exactly one skipped lock immediately after exit. The desktop now prompts the operator to refresh when files are still in use. The single-take test waits up to 40 times at 50 ms intervals only on that explicit lock. A missing or rejected row, duplicate, partial list or persistent lock fails. The separate active-writer test still requires immediate exclusion.

The updated interruption lab passed open, capture, room and finalize with two restarts and identical source hashes each. Injected short write and disk-full produced no output. The backup readback stall permitted a new take in 489 ms without publishing a partial copy. The eight-source reserve, reserve with failed manifest and isolated relay stall retests decoded every ISO with no reported losses. The clean dcab6c4 verifier also repeated the full hour readback below with identical counts and hashes. Fourteen harness and 212 desktop tests passed after the scan changes.

## 06 · Verification and recovery copies

- Hosted [Windows](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50850251354) and [CodeQL](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50850238856) checks passed for discovery at d6201e6. The local SDK verifier build passed 139 native and 200 managed tests.
- With matching local FFmpeg and FFprobe 8.1.1, run the validator with --recover-test. One 720p30 ISO, three interrupted 1080p30 ISOs and two ISOs with failed manifest replacement passed. Each recovery decoded both tracks of the source and remuxed copy and compared frame counts and endpoints. One interrupted video reached 15.369767 s and audio reached 15.360000 s. That measures playable media only.
- Missing tools, an unlisted ID, a stale cancellation, a destination inside the original take, an existing destination file, an audio-only file and unreadable media were rejected or labeled partial as applicable. Cancellation and retry tests preserved original hashes. The isolated lab with --copy-full injected a short write and a disk-full error and left no published or partial output. All four interruption windows still passed.
- Keep a physical disconnect, application restart with an operator, and editor acceptance open. No FFmpeg binaries are included. A separate verified backup and a second recorder are still required for handoff and redundancy.

### Verification of the retained hour

A fresh 854d688 node discovered the earlier pending hour once, as incomplete. In-app verification reported a partial first video after 62,011 frames and 2,066.998167 seconds. Its audio and both second-file tracks verified. Direct FFmpeg framecrc replay with the same decoding arguments reached the end without errors. The old result lacks the reason for stopping. Record a fixed failure code alongside observed endpoints, retaining the existing timeout, error and completeness rules.

The diagnostic build passed 159 native and 212 managed tests. On retry both files verified with 108,002 video frames and 168,751 audio frames each. Two fresh processes each discovered the pending take exactly once as incomplete. All original SHA-256 hashes matched before and after verification. The cause of the first partial result remains unconfirmed. A successful decode does not change the journal outcome.

### Recovery results on the desktop

Three tests initially reproduced misleading success displays after a refresh with a reused ID, a rejected retry and a verified playback copy from a partial original. The desktop now binds the reply to the catalog entry, job and operation, labels the two sets of tracks separately and shows only known decoder failure codes. The original journal status stays unchanged. Two further cases exercise mismatched job updates and cancellation of work without an associated entry. The local Windows SDK build passed all 159 native and 217 managed tests. Physical drive loss and operator review remain open.

## 07 · Guest confirmation and isolation

- Hosted Windows and all three CodeQL checks passed at aa8afac. The local SDK build with rebind passed 145 native, 204 managed and seven harness tests. The isolated lab passed four interruption windows and injected disk-full. Tests cover duplicate names, persistent ID conflict, a rename, an obsolete roster, a stale take, an assigned guest and cancellation. Comms tests exercise losing a recipient, role or virtual microphone and dropping local key renewals during a room move.
- In a 22 s synthetic room move with three routed guests all stayed held through the return. The fake operator confirmed each guest individually. Each journal contained one matching interval and a fresh binding per slot. All nine slates were observed with 20.6 ms worst skew and 1.5 ms worst camera spread. No foreign colors or tones were detected. Fake IDs were unchanged across rooms. This does not validate real callback ordering, recycled IDs, namesakes in a live room, Comms privacy or a live recipient.
- The streaming decoder checks each guest's color signature and compares 10 ms audio windows with eight fixture frequencies. Padding, bursts and low-energy packets cannot establish identity. Compare slates across the entire take and count missing and extra events. The 720p30 recovery and plan smoke passed. Eight 1080p30 guests, three silent, ran 20 s with ten slates, 30.0 ms worst skew and 5.1 ms worst spread. Four 60 fps guests converted to 720p30 ran 15 s with eight slates, 9.5 ms worst skew and zero spread. No missing or extra slates in those runs.

## 08 · Storage and duration

- [Windows](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50852086028) and [CodeQL](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50852079421) passed on recovery revision 05ae377. The local capacity build passed 143 native and 202 managed tests. Boundary checks cover 165,875,483,648 bytes for eight default ISOs over two hours, one byte short, invalid values, no plan, rate growth, reserve and overflow.
- Two synthetic 70 s runs with eight 1080p30 sources and three silent participants passed. The first ran without a plan. The second used --plan-test, which rejected an oversized plan twice, invalidated a stale destination, measured aggregate growth after a full minute and flagged a deliberate early stop. Worst paired skew was 4.8 and 5.1 ms respectively. First-clap spreads were 2.3 and 7.6 ms. Both runs ended together.
- The final local 720p30 one-source smoke passed with both --plan-test and --recover-test. The check uses a small disposable file. Sustained writes, a generated full encoder and relay rehearsal, late changes to available space, reserve-drain selection and real volume failure still require evidence. No autonomous stop was added.

### Sustained storage

- At f02da88 the hosted Windows job passed. GitHub analyses 2455352599, 2455345822 and 2455340480 returned zero findings. The default branch still listed 29 open alerts. No open Dependabot or secret scanning alerts or GitHub issues were returned. This does not close the main-branch gate.
- The local Windows build passed 146 native, 204 managed and eight harness tests. The storage control is separate from recording. Set planned minutes and select Test drive for 30 seconds. A synthetic two-source check wrote 170,803,200 bytes in 30.000 s, with a 45.683 ms worst write and flush, zero missed deadlines and no remaining probe folder. That test covered this machine and drive only. Test physical disconnection and reserve behavior separately.
- Rehearse with node scripts/validate-edge-iso.mjs --out build/qa --rehearsal --minutes 15 --seconds 60 --sources 2 --feeds srt --concurrent. Change the destination, schedule, relay, bitrate, format, source count, silent inputs and encoder policy to the exact test profile. Use --software for a separate software test. The CLI writes a private results.json and resources.jsonl beside generated media. Never attach the raw directory. Invalidate a run on any configuration, driver or binary change. No generated profile authorizes live operation.

### Simulated storage pressure

On the isolated two-source lab, a quick preflight passed but a changed reading at start refused the take in 17 ms. A separate recording reported under ten usable minutes at 555 ms, reached reserve at 5,087 ms and removed the remaining-time estimate on simulated drive loss at 10,126 ms. Both writers continued until a manual stop and decoded without reported loss. With reserve and a failed final manifest, the node reported incomplete and both files decoded. These are injected readings on a writable host. Physical drive, power-loss and real reserve-drain drills remain open.

### Checking a previous rehearsal

With a clean build, add --require-rehearsal followed by a prior private results.json to a new --rehearsal command. Keep the same output root, planned duration, driver, armed slots, settings and binaries. An earlier run must cover at least 60 seconds with successful storage, measurements and the requested encoder paths. The new run still performs every check, including configuration revision through stop. No profile data is applied to the desktop or used to authorize live recording. Twelve harness tests passed, including changed profile, dirty tree, short, dropped-frame and fallback cases.

Two 60 s synthetic rehearsals on the clean 4325047 tree passed with the same output root, 15-minute plan and two 1080p30 sources, one silent. The second required the first result and verified the profile match. The runs measured 39.8 and 29.2 ms maximum A/V skew and 0.8 and 0.5 ms maximum camera spread, with all 30 slates. A separate two-source stalled relay stopped recording in 64 ms. Eight sources with the longer blocked relay all decoded through about 10.91 s without reported loss. Feeds cleared in 564 ms.

## 09 · Concurrent receivers and resource observations

- With two 1080p30 sources, --seconds 30 --concurrent --receiver-cycle disconnected S1 while S2 stayed connected. S1 returned during capture and both stayed connected through stop. Separate SRT and NDI runs observed all 15 slates with 31.9 and 34.9 ms worst skew respectively. Worst camera spreads were 1.3 and 0.9 ms. The receivers were local FFmpeg listeners and NDI probes. Repeat with Pro for qualification.
- The two-source SRT rehearsal above also measured 60 seconds of hardware encoding with two independent encrypted receivers and 12 resource samples. Peak per-process CPU was 0.938 percent of machine capacity, busiest process GPU engine 27.2 percent, largest private size 625,397,760 bytes and peak handles 730. Neither relay skipped a frame. All 30 slates were present. Worst skew was 35.1 ms and worst camera spread 0.9 ms. First-to-last changes were -0.5 and +0.2 ms. The short window does not qualify memory stability.
- Resource sampling requires PowerShell 7 and Windows GPU Engine and LogicalDisk performance counters. Missing evidence must trigger review. Check the 10-minute medians after warmup against the release criteria, including process changes. Use --cycles for ten successive recordings on a single node without relay receivers. Retain any failure and explain it before retest.

### Cycling investigation

The first two-source ten-cycle run **failed** the 10 percent idle private-memory check. Private bytes rose from 3,616,768 to 4,022,272 (+11.2 percent). All ten takes released both helper processes, decoded both tracks and returned the node to 128 handles. This does not establish a leak or stability. Keep the gate open and run --cycles 30 to check the trend over a longer series without resetting the node.

The 30-cycle extension also failed, from 3,649,536 to 4,149,248 private bytes (+13.7 percent). The controller retained the last process handles and mapping objects until the next take. Discard finished writers after copying terminal health and confirming exit. An initial ten-cycle retest passed from 3,616,768 to 3,801,088 bytes (+5.1 percent), 130 handles on every idle sample. This is insufficient to attribute the earlier growth to those resources. Retest 30 cycles and the hour before closing.

The first isolated heap diagnostic used 30 two-source cycles at 720p30. Every cycle released both writers with 130 controller handles. From first to last idle sample, thread count fell from 12 to 9. Process private bytes rose 3,715,072 to 4,284,416 (+15.3 percent, **fail**). Default heap allocated bytes rose 1,570,926 to 1,594,702 while committed bytes rose 2,125,824 to 2,789,376. This is consistent with retention of free pages. It does not establish stability. Compare with an isolated request to reclaim unused pages after writer drain.

A separate 720p30 lab retest asked Windows to optimize only the node's default heap on the drain worker after stop. Private bytes rose 3,637,248 to 3,801,088 in ten cycles (+4.5 percent) and 3,571,712 to 3,903,488 in a new 30-cycle run (+9.3 percent). The latter ended with 1,611,822 allocated bytes, 2,502,656 committed bytes, nine threads and 130 handles. Both tests passed the original thresholds. The production implementation checks that writers are released first. Retest at 1080p30. No claim of long-run stability.

On the regular c0d5935 node, 30 two-source 1080p30 cycles returned 130 handles on every idle sample. All writers exited and media decoded. Private bytes rose 3,665,920 to 4,059,136 (+10.7 percent, **fail**), with a peak of 4,096,000. Keep the ten percent gate. Reclamation alone has not consistently returned to baseline.

A local allocation counter compared 1,000 serializations of the same 6,940-byte synthetic eight-slot status document, compiled with MSVC /O2. Writing fields into a single output reduced counted C++ allocation calls from 2,835,002 to 119,002 and total requested bytes from 139,769,064 to 30,806,064. Output hashes matched. This experiment measures temporary allocations only. It cannot prove a reduction in idle process memory. The updated local build passed 153 native and 212 managed tests including nested strings, integer boundaries and exact decimal round trips.

### Load retests after d6435de

| Synthetic Windows x64 profile | Measured result | Decision |
| --- | --- | --- |
| Two 1080p30 sources, 30 cycles of 10 seconds | Stopped on cycle six. Peak encoder backlogs 28 and 32, zero reported media loss in that take. | Fail. Limit 30. The 30-cycle trend remains open. |
| Eight 1080p30 sources, three silent, combined NDI for 60 s | Storage wrote 683,212,800 bytes in 30 s, worst 67.030 ms. All 30 slates, worst A/V skew 33.4 ms, spread 5.5 ms. No ISO loss. Sender skips by slot 1, 2, 2, 3, 5, 7, 5, 3. | Fail. Added a gate for relay skips during capture. |
| Same profile with SRT, first attempt | Storage wrote 683,212,800 bytes in 30.001 s, worst 64.355 ms, six missed deadlines. | Fail before capture. |
| SRT retest without a concurrent build | Same write count and duration, worst 52.992 ms, no missed deadlines. All eight receivers through stop with zero reported skips. All 30 slates, worst skew 22.4 ms, spread 12.8 ms. Four ISOs used software encoding. | Fail for requested hardware profile. Mixed encoding needs a separate rehearsal. |
| Two 720p30 software outputs, 60 s with 15-minute plan | Storage and all 30 slates passed, worst skew 6.3 ms, spread 0 ms. GPU counters distinguish system activity from processes without an attributed engine. | Short synthetic pass only. |

Hosted Windows and CodeQL passed at d6435de. These results do not qualify a live show or establish a cause for storage or relay stalls.

### Retests after 990afa1

[Windows](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50863129843) passed including the hosted installer fixture. [CodeQL](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50863116997) reported zero results in all three analyses for the PR head. The 29 alerts remained open on main. The Dependabot, secret scanning and security advisory queries returned zero.

The separate 30-cycle run with two planned 1080p30 sources decoded both tracks after every take, released all helpers and returned 130 node handles every time. Private bytes rose from 3,596,288 to 4,517,888 (+25.6 percent), remaining at that last value for cycles 23–30. **Failed** the 10 percent comparison. The first take lasts ten seconds and subsequent takes last about five seconds. The plateau alone cannot establish resource stability.

The revised relay build passed 148 native and 207 managed tests. Two sources over encrypted loopback SRT ran for 30 seconds with receiver loss and return. All 15 slates passed, worst skew 28.0 ms and spread 0.5 ms. The NDI sink now retains at most two 1920×1088 I420 pictures per sender for the asynchronous SDK call. On a 60-second run with eight 1080p30 hardware ISOs, three silent and eight local NDI receivers, all senders reported zero skips during capture. All 30 slates passed, worst skew 30.2 ms, spread 5.6 ms and file-end spread 21 ms. Storage missed zero deadlines. Twelve resource samples reported peak process private bytes of 313,802,752. This short synthetic pass needs a repeat with receiver faults, prolonged network failure and actual Pro receivers. Node destruction still waits for any outstanding vendor teardown.

### Hosted slate failure

[Windows at e3d3963](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50865106311) failed the single-source 720p30 smoke. Of 301 output frames, 280 were real input pictures. The encoder reported 0 drops, peak backlog 4 and no lost audio packets. Four slate pairs were measured, with one missing and one extra event. The log lacks the individual timestamps needed to identify which event was lost. [CodeQL](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50865099442) passed all languages.

A deterministic test reproduces one possible cause. Two arrivals can map to the same constant-rate slot and the second replaces a one-picture flash. Generate a pulse spanning one output period plus one more input picture in constant-rate tests. Preserve single-picture source-rate testing, unchanged skew and missing-event limits and all frame loss checks. Count every rising edge, even a second pulse within 500 ms. Retain per-stream cadence and synthetic event times in the report for diagnosis. Nine harness tests passed. The hosted Windows rerun at 22a5e87 passed all five slate pairs with 15.7 ms worst skew, no missing or extra events, release asset validation and the SDK-free installer drill. CodeQL passed for the three PR languages.

### Reserving hardware for ISO encoding

The SRT CPU option explicitly selects libx264 for relay video only. Automatic relay selection remains the default. The state reports connected encoder paths and audio frames dropped by the bounded SRT queue. The updated rehearsal requires the selected paths, zero sender skips and zero unexpected queue losses. One receiver can be interrupted deliberately. Losses during that interval are reported separately. Local tests passed 149 native, 209 managed and nine harness cases. [Windows at b3f8945](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50866759274) passed with one libx264 SRT receiver, a deliberate disconnect and reconnect, 64,320 discarded relay audio frames including the outage and 20.7 ms worst ISO skew over 15 pairs. The discarded frames are relay queue losses, separate from file integrity. The follow-up clears any queued audio on reconnect before restarting with the latest picture.

Verify eight simultaneous SRT receivers, real Pro reception, transmission stalls and deployment capacity. The earlier automatic profile remains unqualified.

### One-hour diagnostic with two hardware writers

The synthetic e0707f7 development build (dirty packaging tree) recorded two 1080p30 sources for one hour. It had no relay or live Comms. Both files ended together. All 1,800 slates were present with no extras. Worst camera spread was 7.1 ms. Worst paired skew was 17.1 and 18.6 ms with changes of −4.2 and +1.6 ms. Across 720 samples the peak per-process CPU was 0.659%, peak attributed GPU engine 2.5%, peak private bytes 147,390,464, maximum handles 620 and peak sampled drive write latency 0.94 ms. These process peaks do not measure aggregate machine headroom.

**Resource review required.** The table gives private bytes in KiB and handle medians after the ten-minute warmup. A short separate copy drill ran during warmup and development builds shared the machine during part of the run.

| Process | 10–20 min | 20–30 | 30–40 | 40–50 | 50–60 | Change | Handles, first to last |
|---|---:|---:|---:|---:|---:|---:|---:|
| Controller | 3836 | 4104 | 4172 | 4024 | 4028 | +5.0% | 141 to 141 |
| Writer A | 134168 | 134168 | 134172 | 134184 | 134588 | +0.31% | 609 to 607 |
| Writer B | 136464 | 136476 | 136928 | 137816 | 137816 | +0.99% | 603 to 601 |
| Fake engine | 5500 | 5500 | 5500 | 5500 | 5500 | 0% | 66 to 66 |

All three Edge processes triggered the three-window increase check. The controller later dropped and one writer leveled off. Private bytes cannot identify outstanding allocations. Keep the check and repeat on the deployment profile.

### Isolated relay retests using dfe8690 binaries

The two-source 30 s NDI receiver interruption passed with all 15 marks, worst skew 39.6 ms and spread 0.8 ms. The eight-source 60 s NDI check with three silent guests passed all eight hardware paths and local receivers. Each stayed through stop, measured 30.00–30.01 fps and reported zero sender skips. All 30 slates were present. Worst paired skew was 15.8 ms, camera spread 4.5 ms and file-end spread zero. Twelve resource samples measured peak process private bytes of 136,581,120. The worst write and flush in the probe was 42.770 ms.

A separate eight-source CPU SRT rehearsal failed before capture. The storage check wrote 683,212,800 bytes with one missed deadline and a 128.673 ms worst write and flush. A lab rebuild overlapped the drive check. Retain the failure independently of any subsequent result.

The CPU SRT retry used another directory on the same volume outside the synced workspace with no concurrent build. The 30.001 s write probe missed zero deadlines and the worst flush was 9.329 ms. Neither the destination nor concurrent build can be isolated as the cause of the first failure. Eight loopback libx264 feeds and eight 1080p30 hardware writers sustained 60 s with three silent participants. No relay audio frames were discarded and no sender frames skipped. All 30 slates were present. Worst skew was 29.1 ms, worst spread 8.8 ms and end spread zero. Twelve samples measured peak process private bytes of 232,161,280. This evidence covers only synthetic loopback reception.

### 1080p cycles and room transitions

At ac1957f the regular build passed 30 two-source 1080p30 cycles. Private bytes rose 3,612,672 to 3,854,336 (+6.7 percent). All idle samples had 130 handles. Both files decoded on every cycle. [Windows CI](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50883007778) and [CodeQL](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50882996945) passed. All 29 main alerts matched the inventory. No other open GitHub issues, Dependabot alerts, secret scanning alerts or repository advisories were returned.

Four baseline cases passed first try. Eight sources with three silent had 2.1 ms maximum absolute A/V skew, 4.3 ms camera spread and 21 ms file-end spread. Four 60 fps sources converted to 720p30 had 6.6 ms worst skew. Two sources with failed manifest replacement passed recovery and three interrupted recordings recovered 15.40 s on both tracks out of 16.00 s.

The 25 s room case **failed** at the 16,000 ms trigger. All three flashes about 33 ms before the move lacked audio. The retry passed. The first run had no source emission trace. A separate 15,985 ms trigger reproduced three missing claps. The fake engine logged three flashes, then cleared all three pending bursts 18.019 ms later before logging any matching audio. The validator must count those missing pairs. Reproducing the timing does not prove the cause of the first failure or qualify a live room move.

The routine fixture now triggers between two-second marks. The instrumented 17,000 ms case passed all ten pairs with 21.1 ms worst skew and 1.4 ms camera spread. Keep an explicit --room-move-at-ms option for diagnostic cuts, preserve per-track observations and retain pending and not-started counts at each room boundary. Review the private fixture log if counts are unavailable. Never wait to release real room media to finish a test pulse.

### Cross-writer audio placement

The [hosted room test at 6f25ea7](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50885310906) failed with maximum A/V skew of 53.8 ms on S1. Both 720p30 software files contained ten complete pairs. The camera timestamps matched but the S1 audio markers were 50 ms later than S2 at each of the first six marks. After rebind the difference was about 1.5 ms. Neither move interrupted a burst. The other checks after this step did not run.

Polling time alone cannot distinguish delayed drains from silence. Stamp the PCM slot at the producer and use the latest accepted packet in the batch to anchor its endpoint. Preserve the ordinary jitter allowance inside speech and use the exact first placement for stamped audio. Old and unusable stamps retain the existing fallback. The local SDK build passed 155 native and 212 managed tests. Tests exercise two consumers polling 50 ms apart across wrap, absent and stale stamps, unchanged slot size and actual ring reads. The mechanism is consistent with the observed error, but the original run had no producer timestamps. Recheck hosted and live A/V.

### Encoder queue during camera gaps

The [48a952f hosted run](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50886530507) measured 39.7 ms maximum skew on the initial smoke and 11.6 ms on both room files with ten complete pairs each and zero camera spread. The room gate still failed. S2 reached 33 queued samples against the limit of 30, S1 reached four. Neither reported drops or audio loss. Later steps did not run.

During a gap the one-second heartbeat could submit 30 or 60 grid frames consecutively. Advance fixed-rate video at 100 ms intervals, sample backlog during repeats and defer heartbeat work at the writer limit. Retain the one-second variable-rate heartbeat. Check both fixed rates with software encoding and rerun the room transition with the existing limits.

A second check covers a four-second camera gap followed by one late frame and no audio. A returning camera and final grid fill previously bypassed the cap inside a batch. Stop now supplies missing audio first and waits up to two seconds for queue space before reporting incomplete video. Live arrivals can be dropped and counted at capacity. A successful stop must still contain every scheduled sample. The hard writer bound and the stricter qualification threshold are separate.

### Retests at 854d688

[Windows CI](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50897837463) passed 158 native, 212 managed and 13 validator tests. Both room files contained ten paired slates, 12.1 ms worst skew and seven queued samples each. The delayed journal, emergency shutdown and recovery checks passed. [PR CodeQL](https://github.com/iamfatness/CoreVideoEdge/actions/runs/50897826666) returned zero results in all three languages. Targeted original and candidate header results were 29 and zero. All original alert coordinates still matched open alerts on main.

The local SDK build passed the same suites and NuGet audit. All five baseline scenarios passed. The 60-second eight-source run measured 4.2 ms worst paired skew. Three hardware room files measured 8.2 ms, two software room files 5.6 ms and four 60-to-30 files 2.4 ms. Failed manifest recovery passed. Three interrupted files had at least 15.36 s of playable media after 16 s. Separate 60-second eight-ISO runs with eight local receivers measured 12.3 ms worst skew for encrypted CPU SRT and 3.0 ms for NDI. Both retained all 30 slates and all receivers through stop with zero unexpected disconnect samples. These synthetic profiles do not qualify a full production show or automatic eight-way SRT.

## 10 · Handoff

- Hosted Windows and CodeQL passed at f18c086. A local SDK build passed 147 native and 206 managed tests. Copy fixtures verify a known SHA-256 value, an identical existing file, corrupt data, a hard link, cancellation and a different existing report.
- With two synthetic 720p30 ISOs over 10 seconds, --plan-test --recover-test journaled a named marker with UTC and offset, refused an obsolete take and invalid labels, decoded both tracks, remuxed recovery copies and independently checked hashes on a separate byte copy. Report rows matched original hashes and input dimensions. The retry was idempotent. A deliberate mismatch preserved the conflicting bytes, withheld the report and left both originals unchanged. The target was on the same volume. No independent backup is claimed.
- Retry continues at file boundaries. Keep secondary disk loss, independent power and recorder, Pro offsets and drift and actual editing application acceptance open.

An SDK-free isolated node held backup readback for ten seconds with a partial file open. A new synthetic two-source take began in 630 ms. The old job returned cancelled, removed its temporary file and published neither a file nor a report. Both new writers advanced without reported loss and all hashes in the prior take were unchanged. Repeat with a secondary drive disconnect. The new cross-tab strip displays the current phase, timer, usable minutes and highest-priority writer issue with the first observed time. Verify its operation in the installed app.

### Timing handoff

The media summary now distinguishes first decoded presentation, last endpoint and the span between them. It also retains the probed average frame rate, skipped cadence, preroll and peak encoder backlog in handoff evidence. The updated SDK build passed 151 native and 212 managed tests. The [paired slate worksheet](PAIRED-SLATES.md) compares operator-entered Edge and Pro measurements using the supplied limits. Eleven harness tests passed. A separate command-line test produced the expected +200 µs final video drift, detected an excessive middle mark and preserved an existing report. No live offsets or tolerances are inferred from the example.

The two-source 720p30 recovery and handoff check measured the first file from zero through 10,066,667 µs of video and 10,069,333 µs of audio. All file rows passed the duration and cadence checks. Both originals remained unchanged through remux, byte copy, retry and mismatch refusal. Five paired slates had 40.3 ms worst skew and zero camera spread.

## 11 · Support export

Managed tests passed 207 cases after adding the diagnostic snapshot. A fixture embedded canaries in roster, account, URL, meeting, device, relay, warning and marker fields. Only summary.txt and diagnostics.json were archived. Both files matched their preview. Verify the installed UI and retention policy before distribution.

### Packaging checks

The local SDK build for the Record display passed 147 native and 207 managed tests. Eight validator tests passed. The UI now reports last input size, encoder path, peak backlog, inserted silence and audio packet loss. Preflight warns about unverified encoder capacity and the eight-way relay combinations above. A hardware-to-software switch is a separate warning.

A development trial from d6435de with uncommitted packaging changes passed the staged fake-engine state exchange, clean exit and headless Routing render. It verified the restored .NET 10.0.16 runtime, SDK 7.1.5.43953 bin inventory, ZIP readback and three sidecar hashes. This was an unsigned local package. No installer was run on the development PC.

A separate throwaway NSIS fixture compiled with signing enabled for the uninstaller and setup. Verification accepted the expected CoreVideo signer with an untrusted root and rejected a modified probe. No certificate was installed or exported. The self-signed option is authorized only for a labeled test beta. It does not satisfy public publisher trust for production. The hosted installer drill uses synthetic SDK-free builds. Verify the actual signed files on disposable Windows, including upgrade from the previous beta, settings and recording preservation, failed installation and rollback. Runtime redistribution and retention decisions remain open.

## 12 · Release verification

The [release checklist](TEST-BETA.md) defines the private approval record, publication steps and recovery from a failed release. Publication is off by default. The SDK-free asset fixture passed correct checksums, a different commit, altered installer, incorrect signing mode, extra file, traversal and private-config cases. A separate readback of all six files from the unsigned local trial passed. Launching the extracted folder separately returned a fake-engine state, a clean exit and a headless Routing image. The installed verification script has only been syntax checked and its shared launch and inventory functions exercised. Do not infer installed or remote verification from these tests.

The qualification fixture starts with 28 untested gates. It checked missing or malformed results, stale commits, live flags, a CodeQL warning, open alerts, an unfixed alert and a reused release ID with in-memory data. Both the pre-signing and publication checks passed these fixture tests. No real approval or release operation was exercised.

The 208 managed tests passed after moving the recording tally into the persistent strip. A 960×640 fixture render showed both Routing controls and the strip without overlapping at the minimum width. Actual operator interaction on the deployment monitor remains open.

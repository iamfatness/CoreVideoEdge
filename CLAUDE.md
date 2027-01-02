# CLAUDE.md: working guide for CoreVideo Edge

Product and commands: `README.md`. Control API: `docs/PROTOCOL.md`. Update this
file in the same change as any substantive work.

## Scope

- Each ISO worker reads rings and writes Media Foundation on separate
  threads through `IsoWriteQueue.h` (one second of pictures, Pro #1702).
  Only the writer thread reports progress. Rerun `stall-lab.mjs video ride`
  and `audio ride` plus `video 65 --continue` after changing either thread.

- A waiting-room join (engine `waiting_room`, Pro #1371) has no join timeout
  and shows `waitingRoom`; Leave cancels. Rehearse with the fake engine and
  `COREVIDEO_FAKE_WAITING_ROOM_MS` longer than 90 s.

- SRT feeds are BT.709 limited range and labelled (`SrtFeedArgs.h`, Pro
  #1452): Pro's SRT input reads the label and falls back to BT.601 without
  one (75 % green decoded 15,223,5 unlabelled; 0,190,0 labelled). The pacer
  repeats the latest picture through a stall of up to 2 s and counts longer
  skips as `droppedVideoSlots`. Pin argument changes in FeedTargetsTest.

- Tie a recovery result to the accepted job, operation and selected catalog
  entry. A refreshed catalog can reuse a take ID. Show original and copy
  tracks separately and keep loss unknown after an interruption.

- Measure journal submission through durable flush, including queue time.
  Exercise both journal and journal-queue in the isolated lab. Keep actual
  final ten-minute medians for shows that end between sampling windows.

- A crash can leave a writer briefly in use while Windows closes its job.
  Keep the live lock check immediate. In single-take interruption drills only
  retry an explicit lock, never a missing, rejected or ambiguous result.

- Preserve observed frame counts and endpoints on partial verification.
  Report only fixed failure codes. Do not retain decoder output, file paths
  or command lines in failure details. Test long files as well as short clips.

- Drain the journal before sealing the manifest. A flush over two seconds
  keeps the take pending even when every ISO finalized. Use the isolated
  journal drill to check the manifest, terminal event and local index together.

- Exercise both fixed rates during camera gaps. Keep CFR heartbeats short
  to avoid queueing a second of repeats at once. Include encoder backlog
  during repeats when checking the unchanged rehearsal limits. All video
  paths must respect the writer cap, including late frames and finalization.
  A missing encoder queue measurement cannot authorize a new submission.

- Keep node stdin on the dedicated writer. A stalled pipe must leave the
  desktop responsive and a closing client must discard queued starts. Run
  scripts/tests/ClientShutdown only against a disposable isolated fake lab.

- The miniaudio CI check compares the 29 original locations in
  docs/RECORDING-PROGRESS.md with the candidate under one pinned CodeQL
  query. Keep the baseline immutable. Verify alert closure on main separately.

- Export only an explicit preview of SupportSnapshot. Test the archive with
  seeded private fields. Never attach node logs, configurations or take reports.

- Compare Edge and Pro marks with scripts/compare-slates.mjs and
  docs/PAIRED-SLATES.md. Keep input and report private. Use the agreed
  tolerances. Entered times alone do not prove a rehearsal took place.

- Use backup-take for a verified byte copy of a closed session and recover-copy
  for a remux. Keep the original manifest unchanged. Record marker acceptances
  as queued until journaled. Keep take-report.json private. A hash match alone
  cannot qualify a backup recorder.

- ISO timeline tests must cover both legacy and producer-stamped audio.
  Preserve the shared memory layout and first-packet anchor. Rerun the
  constant-rate room move after changing the engine or writer clock.
- Schedule ordinary synthetic room moves between claps. Use --room-move
  --room-move-at-ms 15985 to stress the cut itself. Keep split pairs
  reported as failures and compare the fake fixture log with the gap times.

- Test late-space, reserve and reserve-manifest only with
  scripts/stall-lab.mjs and --isolated. They simulate capacity readings
  without changing a real drive. Keep physical drive tests separate.
- A prior synthetic rehearsal can be compared with --require-rehearsal
  followed by its private results.json on a new --rehearsal run. Use
  the same destination root, binaries, plan and driver on a clean tree.

- Run the validator with --concurrent for independent receivers throughout
  capture and --receiver-cycle for a separate loss and reconnect drill.
  Use --rehearsal --minutes N --seconds 60 or longer to sample resources.
  Keep local QA data private. Reject missing samples, encoder mismatches
  and changed profiles. A short generated run cannot qualify a show.

- Keep JSON token bytes stable when optimizing status emission. Exercise
  escapes, integer boundaries, decimal round trips and the take journal.
- Only request heap reclamation on the drain worker after writers exit.
  Keep memory thresholds independent of the allocator hint.

- For idle memory diagnosis use --cycles 30 --heap-lab --bin build/isolated-lab/bin
  after building the isolated fake-only lab. Compare allocated and committed
  default heap bytes, process private bytes, threads and handles. Retest the
  shipping build independently. Do not use the lab as release evidence.

- Require operator confirmation after a guest discontinuity. Preserve recording
  slots, clear Comms keys and latches and require fresh audio and video bindings.
  Never use names as proof or persist SDK identity values. Run --room-move with
  the fake engine and check every slate, color signature and guest tone.

- Use RecordingCapacity for both quick preflight and the start-time recheck.
  Report GiB for binary sizes. A small write and a positive space estimate
  cannot qualify hardware, relays or sustained throughput. Keep stop manual.

- Media tools run only from the operator's configured COREVIDEO_FFMPEG_DIR.
  Never resolve an executable from a take directory or remux in place.
  Exercise the synthetic validator with --recover-test and the isolated lab
  with --copy-full. Check both tracks and preserve all original bytes.

- Use the read-only recovery catalog for discovery. Never treat a lock
  filename, a journal timestamp or a closed manifest as playback evidence.
  Re-run the isolated synthetic interruption drills after changing ownership,
  journaling, control shutdown or recovery. See scripts/recovery-lab.mjs.

- Require the exclusive take lock, pending registration and flushed initial
  journal before opening ISO files. The recording manifest describes file
  closure only. Keep incomplete registrations for recovery. Test with
  synthetic profiles isolated under the validation run directory.

- Stage `corevideo-edge-iso.exe` beside the node on Windows. One supervised
  writer owns each ISO. The in-process comparison is restricted to the stall
  lab. Do not infer an encoder failure from file size or silent audio.

- During open and drain only the operation worker owns the session internals.
  Use the guarded transition snapshot from the controller. Copy the take key
  into every completion. Keep legacy command replies terminal. See
  `docs/PROTOCOL.md` for phase and control-pipe semantics. Never assume a
  successful shutdown proves every file was saved.

- Keep ordinary talkback release distinct from control loss. End transmission
  before waiting for media on quit, leave or EOF. Test take transitions in
  `TakeLifecycleTest.cpp` with injected monotonic times and stale events.

- See `docs/WRITER-ISOLATION.md` for the fake-only writer experiment.
  Use `scripts/build-stall-lab.ps1` in its separate build directories.
  Measure the memory cost of all helpers together during qualification.
  Keep the fault harness and all lab executables out of the release.

- Track test evidence and unresolved release gates in
  `docs/RECORDING-PROGRESS.md`. Run `node --test scripts/tests/validator-control.test.mjs`
  when changing validation. Never publish run directories or real-meeting logs.
  Test preview retirement with an active mapped reader on Windows Server as
  well as Windows 11. A slot may be reused before the monitor polls again.

- Recording reliability is proposed in
  `docs/superpowers/specs/2026-12-21-recording-reliability-design.md`.
  Follow `docs/superpowers/plans/2026-12-21-recording-reliability.md` for
  dependencies and gates. Keep proposed commands out of the current API
  reference until implemented and tested.

- 2026-12-21 recording review. Build the operator with .NET 10. Keep the
  miniaudio edits listed in `native/zoom-engine/engine/comms/PORTED.md`.
  Read `docs/RECORDING-REVIEW.md` for the release gates, including fake-only
  crash and manifest tests. A finalized file can still have media warnings.

- 2026-11-08 (v1): Zoom sign-in + join, Sources (subscribe a subset), ISO record.
- 2026-11-09 (owner, v2): routing (Subscribe + ISO, cap 8), Monitor with live
  previews, Engine On, breakout-room survival, record format (1080p/720p,
  source/30/60 — now per slot on Routing), live **feeds to Pro over NDI and SRT** (per routed slot), a
  logo + Pro/Volt-family design, Windows first and designed for macOS.
  Specs: `docs/superpowers/specs/2026-11-09-*`.
- 2026-11-09 evening (owner): Routing never hides or greys a crosspoint and
  never reflows on a click: every cell is live (a click takes the guest to
  that slot: route, move, or replace the occupant; an ISO cell on another
  column does the same with the ISO armed); pending shows only in the cell.
  Per slot, chosen on Routing (toolbar default + row pickers): **Zoom feed
  resolution** (1080p default / 720p / 360p, `set-resolution`) and **frame
  rate** (Source / 30 / 60, `set-fps`) for that slot's ISO and SRT feed; the
  Record tab no longer has a rate. Delivered size shows once, under the slot
  header. Monitor tiles scale to fit the window (`MonitorView.BestItemWidth`).
- 2026-11-09 night (owner): **Comms** -- the ZComms talkback station folded
  into Edge (and later Pro) in our look. Slice 1 (engine + node, this repo):
  Zoom SDK 7.1.5, talkback inside the Zoom engine (`engine-comms`, ported
  ZComms under `native/zoom-engine/engine/comms/`), fake emulation, node verbs
  `comms-*` and the `comms` state object (`docs/PROTOCOL.md`). Spec:
  `docs/superpowers/specs/2026-11-09-comms-design.md`. Needs this node's Zoom
  account to be host or co-host; video never depends on it.
  App (slice 2): `CommsView` /
  `CommsViewModel` (fifth tab, Ctrl+5): a cell IS a talk key (`TalkKey`:
  press = key down, release/capture-lost = key up, Space/Enter bubble), ALL
  CALL, Latch, Edit talent (16 chips), Settings drawer, lamps, one-line ops
  strip; digits 1-9 / Space panel-scoped, released on window deactivate or
  leaving the tab. Cells/people rebuild only on a structure signature change
  (ZComms law: rebuilding under a press eats the release). On air = Live
  fill; red stays exclusive to recording.
- Still out: compositor, scenes, graphics, program output, streaming, virtual
  camera. Never downgrade resolution automatically to fit more people on one
  node: 1080p unless the operator explicitly picks 720p/360p for a slot.

## Processes

- `CoreVideoEdge.exe` (Avalonia, `app/CoreVideoEdge.Desktop`): sign-in, join,
  routing, monitor, record, feeds to Pro. Owns no media: spawns the node, speaks
  its JSON-line API and reads the node's preview files read-only.
- `corevideo-edge.exe` (C++, `native/src/edge/`): the node. Supervises the
  engine, enforces the subscription cap, records ISOs (Media Foundation),
  publishes Monitor previews (`PreviewPublisher`) and feeds to Pro
  (`FeedSender`: NDI via the runtime loaded at run time, SRT via an FFmpeg
  child per slot). On Windows use an installed NDI runtime or an absolute
  NDI_RUNTIME_DIR. SRT resolves an absolute COREVIDEO_FFMPEG_DIR or absolute
  PATH entries and never passes the meeting environment to the child. An old
  sender reports stopping until teardown finishes, holding the slot against
  reuse. Each sender runs in a private Windows job with its FFmpeg child.
  node scripts/stall-lab.mjs relay 65 --isolated --sources=2 exercises a blocked
  sender without sending media to the network. The optional srtSoftware setting affects only FFmpeg relay encoding.
  Automatic SRT uses libx264 while hardware ISOs are armed (srtReservedForIsos, issue #14): eight NVENC
  feeds pushed four of eight ISOs onto the software encoder. It switches only between takes and restarts the feeds.
  Test with --srt-software separately from ISO software fallback.
  The synthetic CFR slate spans one output period plus one input picture.
  Analyze its leading edge. Keep synthetic cadence and timing evidence in results.json.
  Combined rehearsal fails on any additional sender skips during recording.
- `corevideo-edge-ndi-probe.exe`: receives a named NDI source like Pro's NDI
  input does; used by the validator.
- `corevideo-zoom-engine.exe` / `-fake.exe` (`native/zoom-engine/`): Pro's
  engine, vendored. I420 + audio rings in shared memory. Since Comms it is
  also the talkback station (README deltas 7/8): the comms core is shared by
  the real and fake engines so both run the same ladder.

## Laws learned 2026-11-09 (v2 day)

- **Breakout moves are `left` + `joined`.** The SDK first reports
  `meeting_status` 14/15 (or 5, reconnecting); `EngineSupervisor` surfaces the
  number. Keep engine, slots and take across the move; re-arm on `joined`;
  the 90 s arrival timeout keys on `awaitingArrival_`, never on a display
  string; reset the flags on every exit path.
- **The engine forgets every subscription when raw media stops** (Engine Off,
  room move, lost grant). Re-send all routed subscriptions + ISO arms on each
  inactive -> active `raw_media_status` edge. A guest back with the SAME Zoom
  id must be re-marked present (was a latent bug).
- **Silent guests have no audio ring at all.** The engine creates it on the
  first packet. Anything that must carry audio (ISO, feeds) fills silence in
  real time independent of the ring existing (live: NDI feeds had no audio).
- **Preview fps comes from the engine's frame sequence** (+2 per frame), not
  from how often the 15 Hz publisher sampled.
- **The fake sizes video regions to the frame; the real engine to a fixed
  1080p capacity.** Readers try both.
- **Concurrent child processes + inheritable handles = cross-slot leaks.** Pass
  only the child's handles (`PROC_THREAD_ATTRIBUTE_HANDLE_LIST`), create pipes
  non-inheritable, serialize launches.
- **FFmpeg echoes the full SRT URL (passphrase included).** Never copy its
  lines into state or logs; publish the redacted URL only.
- **The v1 app wrote `"maxSubscriptions": 6` into every edge.json.** An
  upgraded machine stayed capped at 6 under the v2 node's default of 8 (owner
  hit it live). `EdgeSettings.EnsureExists` migrates a v1 file holding exactly
  6 to 8 once and stamps `configVersion: 2`; a value chosen after that stays.
- **Requested is not delivered.** The engine asks 1080p and falls back a tier
  only when `subscribe()` refuses; Zoom may still SEND 720p on a granted
  1080p subscription. `subscriptions[].zoom` + `[zoom-subscribe]` log lines
  tell the two apart; the fake reproduces a refusal with
  `COREVIDEO_FAKE_REFUSE_1080=1` (engine README delta 5). The SDK exposes no
  receive-side frame-rate request: 60 fps arrives only if the guest sends it.
- **Changing a slot's resolution is unsubscribe + subscribe.** The fake (and
  the engine's in-place path) honour only upgrades on a re-subscribe.
- **Validator `--sources 8` fails the clap check on ISO-08 on main too**
  (23 video claps vs 10 audio: false video-clap detections on the fake's 8th
  guest). Pre-existing, not a sync defect; untriaged.
- **A take never greys or reflows.** Cells only lock while a take records the
  slots involved; the node refuses a move/replace touching a recording slot.
  A "Waiting for the node" text line under the row pushed every row below
  down and back up on each click (owner: "refreshes weird"): never reintroduce it.
- **Constant 60 from a 30 fps source probes as 59.99** (`avg_frame_rate`
  27000000/450059) on main too: the validator's `--format 1080/60 --fps 30`
  check fails; 30 from 60 is exact. Pre-existing, untriaged.
- **The app is a GUI-subsystem exe.** PowerShell `&` does not wait for it and
  leaves `$LASTEXITCODE` empty; `render-screenshots.ps1` waits on the process.
- **Tooling trap:** in this environment the Bash tool collapses `\\n` inside
  heredocs (python/JS strings and regexes came out with real newlines). Put
  scripted edits with backslashes in a file written by the Write tool, or use
  Edit.

## Laws learned 2026-11-09 (Comms slice 1)

- **The engine's command dispatch is substring matching** (`line.find("join")`,
  `"quit"`, `"leave"`). Any new verb that carries free text (device names)
  must be routed BEFORE it, by exact command name (`comms_protocol.h`).
- **The real mic can never be open to the room.** Talkback is SILENT while
  our mic is muted (ZComms law 1), so Comms opens it -- but only behind a
  never-fed virtual mic, and `setExternalAudioSource` returning SUCCESS proves
  nothing: without the raw-data licence it can succeed and do nothing
  (ZComms). So: require `HasRawdataLicense()`; after the install the mic
  stays MUTED and un-owned until the virtual mic reports `onMicInitialize`
  -- only then does capture-only stand down and the engine unmute (owner
  ruling 2026-11-09: not even a 1.5 s window was acceptable). No init within
  5 s: stay muted, give up for the meeting, `comms.reason` says the virtual
  mic never initialised. Any later drop (`onMicUninitialized`, flag false)
  clears ownership FIRST then `MuteAudio(self)` at once. All of it lives in
  `comms/mic_guard` (pure, tested); the engine only performs. Never "fix" a
  closed mic by unmuting.
- **Mic ownership is cleared synchronously on every meeting status change**
  (`EngineComms::on_meeting_status`, first line of `onMeetingStatusChanged`).
  A tick-driven reset left `owns_mic()` true across a fast leave/rejoin, so
  the attach-time capture-only mute was skipped. MEETING_STATUS_LOCKED/
  UNLOCKED fire while still in the meeting: ignore them.
- **A non-capture-only join is never given a virtual mic or unmuted** (Pro's
  operator speaks in the meeting); Comms only reports their mute.
- **A held talk key needs an owner.** stdin EOF quits the node, which sends
  `comms_release_all` first; `comms-key` `leaseMs` covers a hung-but-alive
  app.
- **Only one listener per SDK controller.** `EngineParticipants` owns the
  participants controller's event slot; Comms polls the roster (1 s). Never
  `SetEvent` a second listener on a controller something else owns.
- **Auto-assign waits for the bank to form.** Assigning while
  `CreateChannel(16)` answers trickle in piled every guest onto channel 1
  (fake probe). All 16, or 5 s without growth.
- **Device enumeration and WASAPI opens never run on the SDK thread** (it is
  the thread video callbacks and the command loop share). They run on the
  comms audio worker; the SDK thread only does quick getters and the
  talkback calls.
- **The meter must not drive the state line**: `CommsStateEmitter` sends a
  meter-only change at most every 250 ms; anything else at once.
- **A range-for over `json().get(..)->asArray()` on a temporary `Json`
  dangles** (the array lease dies with the temporary). Keep the tree in a
  local first.
- **`IsoMp4WriterTest` line 220 is timing-flaky** (121 vs 120 frames, about
  1 run in 3 on this box, seen before any Comms code). Untriaged.

## Laws learned 2026-11-27 (Monitor layout crash)

- **A size computed in `LayoutUpdated` must not read back a value that moves
  with the size it sets.** Live crash, 8 guests: `MonitorView.StripHeight`
  inferred the strip as tile height minus a computed 16:9 picture; the tile
  height is rounded to whole pixels, so the estimate changed with the width
  and `FitTiles` flipped ItemWidth 440 -> 441 -> 440 every pass until
  Avalonia threw "Infinite layout loop detected" (any 8-tile window 1000 px
  tall, widths ~1357-1771). The strip is now measured directly (the
  `ContentControl.strip` in the tile). `MonitorLayoutSettlesTests` renders the
  real window headless at the sizes that looped.
- **Layout rounding rounds the picture height up.** `BestItemWidth` sizes the
  picture from a whole-pixel room and counts the tile border (`TileBorder`);
  without both, a 3-row grid overflowed 1 px per row and showed a scrollbar.

## Lifted code: keep it lifted

`native/src/modules|core|rpc`, `native/zoom-engine/`, `app/CoreVideoEdge.Core/Lifted`
and `app/CoreVideoEdge.Tests/Lifted` are CoreVideo Pro main @ `8751b8d2`,
verbatim, in Pro's paths and namespaces. Engine deltas are listed in
`native/zoom-engine/README.md`; keep that list exact. Edge-only code lives in
`native/src/edge/` and `app/CoreVideoEdge.Core/*.cs`. When re-syncing from Pro,
re-copy and re-apply the listed deltas. Do not edit lifted files casually.

## Build / test / prove

```powershell
$env:ZOOM_SDK_DIR = 'C:\Users\walla\Downloads\zoom-sdk-windows-7.1.5.43953\zoom-sdk-windows-7.1.5.43953\x64'   # 7.1.5 since Comms (talkback)
.\scripts\build.ps1                                   # Release, both test suites
node scripts\validate-edge-iso.mjs --sources 6 --seconds 60
node scripts\probe-comms.mjs                          # Comms through node + fake (key/assign/tone/latch)
```

On the dev box `scripts\build.ps1` fails on vcvars stderr; build from a
`.cmd` that calls `vcvars64.bat >nul 2>nul`, then `cmake -G Ninja` +
`cmake --build`.

Use `scripts\package-release.ps1` for an unsigned local trial (README "Windows beta").
Install only on disposable Windows. The hosted drill uses SDK-free fixtures.
A self-signed test beta requires explicit opt-in and a clean, qualified commit.
Run scripts/tests/qualification.ps1 to exercise both signing and publication
checks without credentials. Keep actual evidence outside the checkout.
See docs/TEST-BETA.md for the private evidence format. The release audit checks
all 29 fixed alerts on main and exact remote bytes. Never upload a build tree.
Run it from PowerShell, not Git Bash (Bash drops `ProgramFiles(x86)`, so
vswhere/NSIS discovery fails). It works around the vcvars-stderr failure
above itself. `corevideo://` is shared with CoreVideo Pro (HKCU, registered at
sign-in by whichever app signed in last): Edge belongs on its own machine, and
the uninstaller removes the key only while it points at the Edge install.

Ninja single-config: `build\bin\*.exe` is always the build you just made. The
persistent strip owns the REC tally and switches to FINALIZING during stop.
Use the smallest supported window to check the whole strip while changing tabs.
Run the isolated recovery lab with --backup-preempt to hold copy readback
while a new synthetic take starts. The lab needs COREVIDEO_FFMPEG_DIR.
The app renders screens without a window:
`CoreVideoEdge.exe --screenshot <state.json> <screen> <out.png> [--preview-dir <dir>]`
(state lines and preview copies from `scripts/capture-ui-fixtures.mjs`; all of
`docs/screenshots` from `scripts/render-screenshots.ps1`). Look at every
screenshot after a UI change. Never drive the desktop; use the control API or the fake.

## Operator app rules

- Design source: the CoreVideo Edge design brief (tokens, type, screens).
  Tokens live only in `Theme/Tokens.axaml`; `TokenContrastTests` measures every
  pair. Components use token keys, never raw hex.
- A cell, button or value never shows a result the node has not confirmed
  (pending until the state line says so). Node refusal text is shown verbatim
  at its cause.
- Nothing unmeasured is drawn: no fps before the node measured it, no meter
  without a dBFS, no counts before the roster. After 10 s without a state line
  the screens' values are removed (the app polls `state` every second).
- View models (`ViewModels/`) hold the behaviour and are unit-tested for the
  JSON each action sends (`ViewModelCommandTests`). Views stay thin.
- Windows-only seams (`EdgePlatform.cs`): DPAPI token protection and the HKCU
  `corevideo://` registration. macOS: Keychain and `Info.plist` are TODO.

## Laws learned here (do not regress)

- **ISO head loss:** the engine's ISO ring is 4 frames deep. Open every writer,
  THEN take the shared epoch, THEN send `iso_video`, and map rings on every 5 ms
  poll. Arming first lost 24-33 head frames per ISO (more for later ISOs).
- **Writer size:** always open at 1920x1080 and conform frames into it. Opening
  at the first frame's size (Pro's rule) pins a file to Zoom's 360p ramp frame.
- **Audio placement:** a batch read at `now` ENDS at `now`. Anchoring its start
  to `now` turns every late poll into silence that is never removed (drift).
  Gaps under 40 ms are jitter, not pauses.
- **The MP4 muxer interleaves by time.** A track that stops advancing makes it
  hold every sample of the other track, and with throttling off that is
  unbounded (live 2026-11-09: guests who never spoke -> 50 GB, engine killed).
  Silent stems advance in real time (`IsoAudioTimeline::catchUp`, 200 ms
  holdback), a stalled camera repeats its held frame each second, and
  `IsoMp4Writer` refuses to queue past `maxVideoBacklog`. Zoom sends NO audio
  for a silent guest; the fake must be told to (`--silent N`).
- **Conform cost decides frame loss.** The ISO ring is 4 frames (~130 ms). Pro's
  box-filter conform took ~35 ms per 720p->1080p frame and lost ~20% live.
  `edge/FastConform.h` (bilinear, tables) takes ~2 ms. Zoom often delivers
  720p even on a 1080p subscription. Diagnose with the `[iso-diag]` log lines.
- **A failed join is followed by `left`.** Do not let `left` overwrite the
  engine's specific failure reason.
- **Fake clap vs AAC:** an every-sample-alternating burst is 24 kHz and AAC
  deletes it. The fake's clap is a 2 kHz square (engine README delta 2).
- **`MuteAudio(0)` mutes the whole meeting.** Capture-only mutes only the
  resolved self id, or reports `self_user_unavailable`.
- **Windows PowerShell 5.1 `Get-Content` reads BOM-less UTF-8 as ANSI.**
  Round-tripping a file through it double-encodes every non-ASCII character
  (it corrupted the vendored fake engine once). Edit with the editor tools or
  `[IO.File]::ReadAllText/WriteAllText` with UTF-8.
- The fake engine auto-subscribes everyone unless `COREVIDEO_FAKE_ENGINE_AUTOSUBSCRIBE=0`;
  `EngineSupervisor` forces it off for every child.

## Not yet verified (be honest about it)

- **Comms against real Zoom: nothing.** The real engine compiles and links on
  SDK 7.1.5; the talkback path, the silent virtual mic (above all: does
  `onMicInitialize` arrive within 5 s of the install while we are still
  MUTED? If the SDK only initialises it once audio flows, the guard never
  unmutes and `comms.reason` says the virtual mic never initialised -- the
  live gate decides), unmute under capture-only, channel creation as co-host, delivery to a desktop guest, the
  duck, breakout moves (channel re-creation vs the 16 cap) and raw video/ISO
  on 7.1.5 in a live meeting are all unproven. Only the fake (unit tests,
  probe, validator) has run.

- Live A/V skew (there is no clap in a real meeting) and long live soaks. A live
  6-ISO 60 s take passed 2026-11-09 (signed-in join, raw data granted, 0 lost).
- Software-encoder fallback under load (6 x 1080p on CPU) and long soaks.

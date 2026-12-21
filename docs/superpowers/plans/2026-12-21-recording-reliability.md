# CoreVideo Edge recording reliability implementation plan

**Proposed backlog · 21 December 2026 · No implementation tasks completed by this document**

[Specification R1–R7](../specs/2026-12-21-recording-reliability-design.md) · [Baseline review](../../RECORDING-REVIEW.md) · [Current API](../../PROTOCOL.md)

## Delivery order

**Start with PR 01 and the blocked-writer experiment in PR 02.** Find out whether one encoder can be stopped safely before building a recovery UI around a shutdown model. Each numbered change is a reviewable unit. Split helper isolation into its own change if needed. Verify the exact candidate again after integration.

| Milestone | Required changes | Exit decision |
|---|---|---|
| A · Establish evidence | 01, 02 | Reproduce failures deterministically and choose an isolation architecture. |
| B · Preserve the take | 03–06 | Stay responsive, contain one failing writer, locate interrupted files, prove recovery without altering evidence. |
| C · Protect source and capacity | 07–09 | Confirm guest identity, forecast disk use and sustain recording with actual relay and talkback load. Supervised beta candidate only. |
| D · Handoff and production | 10–12 | Prove independent backup, editorial handoff, signed distribution, security status and live rehearsal. |

Release engineering can start 01 and the packaging work in 11 immediately. After 03, identity work in 07 and capacity calculations in 08 can proceed independently of recovery. Verification in 06 is shared by recovery and handoff. Do not enable a feature for a release profile that lacks its required evidence.

## A · Establish evidence

### 01 · Baseline, security closure and repeatable harness — Release engineering · R7

- [ ] Preserve the baseline commit, build configuration, hardware details and per-run evidence. Review the four existing local commits before submitting them through the repository's normal authorization process.
- [ ] Add Windows x64 CI using `scripts/build.ps1 -NoZoomEngine`, .NET 10, Node and pinned media tools. Run native and managed tests. Use a qualified Windows machine for Media Foundation or GPU cases unavailable on hosted workers. Never silently skip a required decode check.
- [ ] On the candidate commit, inspect CodeQL coverage of the vendored header and reconcile GitHub alerts #1–29 individually. Check the default branch after merge. Record absent coverage as unknown. Run NuGet transitive audit, inspect Dependabot and secret scanning, and inventory the SDK, miniaudio edits, runtime and optional tools. Resolve regressions before packaging.
- [ ] Give validator commands and subprocesses deadlines, unique scratch paths, bounded logs and machine-readable results. Keep fault controls exclusive to the fake engine. Verify a child exit or missing FFprobe fails quickly and identifies the step.

**Exit** — Compare the candidate with the local 120 native and 195 managed test baseline and all five media scenarios below. Explain every skipped or changed test. Keep external scan closure pending until the provider confirms it.

### 02 · Writer stall experiment — Native media · R1, R2

- [ ] Introduce a test seam around `IsoMp4Writer`. Block open, video write, audio write and finalize independently on S2, first for ten seconds and then beyond 60 seconds. Inject slow disk probes and an unread stdout pipe separately. Use a disposable test process with a hard external timeout.
- [ ] Trace command latency, worker heartbeat, ring overwrites, private bytes and playable endpoints of healthy slots. Verify whether the production Media Foundation path can actually cancel and release a blocked call within the R1 deadline. A mock timeout alone is insufficient.
- [ ] Record the decision in a short architecture note. Keep a worker in process only with a demonstrated bounded exit for every blocking path. Otherwise build an isolated helper prototype and measure memory, encoder availability, ring drain latency and full-cap throughput against the baseline.

**Exit** — A reproducible trace and an approved implementation choice. If no design meets both the stall deadline and full-load targets, keep the affected profile out of production.

## B · Preserve the take

### 03 · Coordinator and client lifecycle — Native control and desktop · R1, R6 · After 02

- [ ] Add a pure transition model, injectable monotonic clock and fake worker events. Cover duplicate commands, stop during opening, engine loss, EOF, stale completions, reentry and disk errors before changing the controller.
- [ ] Integrate in `EdgeController`, `IsoSession` and `main.cpp`. Dispatch long work off the controller, bound output queues and preserve the start barrier. Keep the old terminal command replies. Add capabilities, operation progress and explicit recording phases.
- [ ] Update `EdgeState.cs`, `EdgeNodeClient.cs`, `MainWindow.axaml.cs` and Record. Remove the conflicting save timeout. Show slow workers, final results and uncertain status. End talkback transmission before waiting for media.
- [ ] Update `docs/PROTOCOL.md` and fixtures with live examples. Exercise current app with new node and new app with current node.

**Exit** — The controller handles state, stop, quit and duplicate requests during slow opens and drains. Late events from take A cannot unlock or modify take B. An app crash ends transmission and requests a controlled stop.

### 04 · Watchdog and fault containment — Native media · R1, R2 · After 03

- [ ] Implement the design selected in 02. For isolated workers, use a versioned, bounded IPC contract and per-worker lifetime management. Match the video epoch, drain audio once and handle timeouts without terminating sibling workers.
- [ ] Add read, conform, write and finalize timings to `IsoSourceRecorder` and independent progress observation. Display stalled input separately from failed output in Record and Monitor. Count substitutions and drops.
- [ ] Repeat the injected faults at two and eight sources, including an encoder refusing hardware, a stalled relay and a blocked output volume. Record queue high-water marks. Check healthy files by decode.

**Exit** — Meet R1 deadlines. A blocked S2 has an identifiable incomplete result. Unaffected slots remain playable. A whole-volume failure clearly identifies all affected slots. No orphan processes or unbounded queue growth.

### 05 · Durable take journal and discovery — Native storage · R4 · After 03

- [ ] Create a journal, per-user index, exclusive ownership check and versioned reader. Register before opening writers. Move filesystem operations off media threads and persist recovery evidence through stop and app exit.
- [ ] Add deterministic fixtures for an old manifest, a missing volume, two node instances, a torn tail, a broken middle record, an unknown version, stale locks, an incomplete rename and a missing final manifest.
- [ ] Stop the fake node before first media, during capture, while moving rooms and during finalization. Restart against the same root twice.

**Exit** — Every known interrupted take is discoverable once. Offline volumes stay pending, active sessions remain untouched and journal failure is visible while healthy capture continues.

### 06 · Recovery and media verifier — Desktop and media tooling · R4, R6 · After 04, 05

- [ ] Add a cancellable verifier behind a tool interface. Decode every video and audio track, report last valid timestamps and distinguish unreadable, partial and verified copies. Bound subprocess time and diagnostics. Test missing tool and disk-full behavior.
- [ ] Implement recovery listing, manual folder inspection, copy-only remux, unique destinations, job progress, cancellation and retry. Present an operator-facing recovery panel and links to files and reports.
- [ ] Compare original hashes before and after successful, canceled and failed recovery. Test path containment, stale ownership, repeated scans, an external drive returning and a copy interruption.

**Exit** — Run the crash and manifest drills through application restart and recovery. Confirm original bytes are unchanged, readable copies decode and unsupported media is reported honestly. The current crash validator alone does not exercise the recovery UX.

## C · Protect source and capacity

### 07 · Guest continuity and talkback safety — Zoom engine and routing · R3 · After 03

- [ ] Pass the existing in-memory persistent ID through roster reconciliation. Test account types, guest joins, renames, same-name collisions, ID reuse and room changes. Record eligibility observations without retaining identity values.
- [ ] Add pending confirmation, roster revision and generation checks in `SubscriptionPolicy.h`, `EdgeController`, recorder, preview and feed consumers. Flush old audio and video data on reassignment. Require fresh evidence before resuming a route.
- [ ] Add Routing confirmation and gap indicators. Clear held and latched Comms destinations for uncertain identities. Exercise focus loss, virtual mic loss, co-host demotion and leave while keyed.

**Exit** — Distinct tones and labeled video confirm zero cross-guest frames or audio, including the first packets after a move. A missing ID or stale confirmation cannot route a namesake. An unintended microphone transmission blocks release.

### 08 · Show preflight and reserve policy — Desktop and storage · R2, R6 · After 03, 04

- [ ] Add duration and reserve settings to `EdgeSettings.cs` and the Record view. Implement one authoritative native calculator shared by preflight and start. Test rounding, invalid inputs, overflow, no duration, exact boundaries and configuration changes.
- [ ] Implement timed scratch writes and encoder rehearsal, then invalidate stale measurements. Test slow and unplugged disposable volumes, late free-space changes, software fallback and a failing manifest while the disk warning is active.
- [ ] Show all actionable warnings, projected minutes, measured encoder and requested versus received resolution. Keep manual stop as the default. Record the operator decision before adding any automatic-stop option.

**Exit** — The eight-stream, two-hour default example requires 165,875,483,648 bytes. One byte below the minimum fails the specified plan. Capacity changes are visible within the five-second polling interval plus one state update.

### 09 · Combined load, drift and long-run tests — QA and native media · R2, R3, R7 · After 04, 07, 08

- [ ] Split `checkFeeds` in `scripts/validate-edge-iso.mjs` into setup, observe, disconnect, reconnect and teardown. Today it disables feeds before `record-start`. Add a concurrent scenario for each supported relay with independent receiver evidence through stop.
- [ ] Track every paired slate by event number across 30 and 60 fps, constant-rate conversion, silent guests and returning cameras. Count unexplained missing and extra events. Stream analysis with bounded memory for long recordings.
- [ ] Run hardware and software profiles separately. Exercise ten start/stop cycles, a one-hour soak and a full-show run. Sample resource use and worker latency. Archive a per-profile pass/fail matrix.

**Exit** — Enforce R7. If CPU fallback or a relay combination fails, declare that combination unsupported on this profile and surface the restriction in preflight. Retain the operator's requested quality.

## D · Handoff and production

### 10 · Verified copies, editorial report and redundancy — Media tooling and production · R5 · After 06, 09

- [ ] Add markers, a per-take media report, hash verification and a resumable copy queue. Disconnect the secondary volume mid-copy and simulate an incorrect destination hash. Start a new take during background verification.
- [ ] Rehearse an independent recorder. Compare slate offsets and drift across Edge and Pro. Import all files into the target editing application and check stems and timing at beginning, middle and end.

**Exit** — No source changes, no unverified copy marked good, and no production claim based solely on a second folder. The operator can identify the usable backup if the primary machine disappears.

### 11 · Packaging, support and rollback — Release engineering · R7 · After 01, finalize after 10

- [ ] Add an opt-in support exporter with preview and redaction tests. Seed synthetic credentials, invitation links, names and device paths and verify they never appear in the export. Exclude recordings by default.
- [ ] Extend `scripts/package-release.ps1` with a protected signing step, runtime verification, dependency inventory and signature validation. Sign shipped Edge executables before generating payload hashes. Sign the installer before hashing it. Keep signing secrets and SDK assets off untrusted CI runners.
- [ ] Test clean install, upgrade from the previous beta, rollback, locked files and uninstall on disposable Windows images. Verify settings and recordings survive. Older builds must not write into newer unfinished sessions. Retain the prior verified installer.

**Exit** — Verify exact commit, unused release ID, signed candidate, hashes, staged app, real SDK runtime and installed fake-engine smoke tests. Missing signing access or outstanding scan evidence blocks production labeling.

### 12 · Live qualification and release decision — Show operator and release owner · R1–R7 · After 01–11

- [ ] Use an authorized rehearsal meeting, installed candidate and independent backup. Record intended platform, role, network, driver, capacity, exact relay, guest count and accepted drift limits. Run the [live checklist](../../RECORDING-REVIEW.md#before-relying-on-a-live-recording).
- [ ] Include early and late slates, guest churn, host permission withdrawal and restoration, camera stalls, receiver loss and recovery, and a separate controlled stop under pressure. Use a disposable environment for destructive failure drills. Compare media and operator observations.
- [ ] Record the release decision per supported configuration. Keep skipped checks visible. After an authorized publication verify tag, commit, downloaded hashes and installer signature. On regression, stop rollout, preserve evidence, close active takes safely and restore the prior tested build.

**Exit** — Production owner and engineering sign off on measured results and known limits. Any missing ISO, unexplained loss, swapped identity, stuck transmission, unbounded stop, failed recovery or unverified backup is a no-go.

## Baseline commands available today

Use a clean Windows test workspace, the matching SDK for the real build and a disposable recording volume. Run each scenario separately and keep its logs. The commands below exercise existing behavior. The new fault controls, combined relay mode and launch recovery tests are backlog items.

```powershell
.\scripts\build.ps1 -ZoomSdkDir $env:ZOOM_SDK_DIR
dotnet list app/CoreVideoEdge.sln package --vulnerable --include-transitive --no-restore
node scripts/validate-edge-iso.mjs --sources 8 --seconds 60 --silent 3 --out build/qa/full
node scripts/validate-edge-iso.mjs --sources 3 --seconds 25 --room-move --out build/qa/rooms
node scripts/validate-edge-iso.mjs --sources 4 --seconds 15 --format 720/30 --fps 60 --out build/qa/rate
node scripts/validate-edge-iso.mjs --sources 2 --seconds 10 --fail-manifest --out build/qa/manifest
node scripts/validate-edge-iso.mjs --sources 3 --seconds 16 --crash-node --out build/qa/crash
```

## Evidence template

| Field | Required entry |
|---|---|
| Candidate | Commit, package hash, runtime, SDK, OS, GPU and driver |
| Profile | Armed slots, input and output formats, encoder paths, storage, relay, Comms, receiver, duration |
| Scenario | PR number, spec requirement, stimulus, expected behavior, thresholds |
| Observations | Command latency, longest stall, memory slope, losses, decode results, drift, tail loss and copy verification |
| Disposition | Pass, fail or untested, reason, sanitized evidence location, owner, follow-up and retest commit |

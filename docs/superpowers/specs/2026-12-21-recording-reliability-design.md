# CoreVideo Edge recording reliability specification

**Proposed for review · Windows x64 · 21 December 2026**

[Evidence and baseline](../../RECORDING-REVIEW.md) · [Implementation plan](../plans/2026-12-21-recording-reliability.md) · [Current control API](../../PROTOCOL.md)

## Release objective

An operator can tell which guest is being recorded, how much time remains, whether each file is advancing and exactly what survived a failure. A bad destination, writer or relay must leave unaffected recordings usable. When Edge cannot prove an outcome, it must say what remains unknown and offer a safe next action.

This document proposes changes to `123995e`. The [current API](../../PROTOCOL.md) remains authoritative until each change ships. Initial scope is one Windows Edge node with up to eight routed guests, a subset armed, 720p or 1080p output, source timing or 30/60 fps, optional NDI or SRT and optional Comms. Validate only combinations the release claims. Keep an independent recorder during qualification.

**P0** covers safe operation and recovery. **P1** covers verified handoff, redundancy and distribution. Signing, security checks and live evidence are mandatory for a production release regardless of implementation order. No changes to Pro, Zoom account privileges, subscription limits or automatic resolution policy are assumed.

## Operator workflow

| Moment | What the operator sees and can do |
|---|---|
| Before the show | Record shows duration, volume, reserve, per-slot delivered format, measured encoder path, last rehearsal and missing checks. Run preflight, inspect blockers or acknowledge specific warnings. |
| During a take | A persistent strip shows elapsed time, estimated remaining time, worst slot and writer status on every tab. Record separates incoming media, encoder progress and observed file growth. A warning names the slot, onset and action. |
| Guest disconnects | The affected slot holds its timeline and shows the gap. Routing offers a confirmed identity match or keeps the slot waiting. Other slots remain live. |
| Stop or close | Show progress such as “6 of 8 files closed · S3 waiting on disk”. Keep controls responsive. Offer Wait and View details. A deliberate emergency exit explains the exact files at risk and requires confirmation. |
| Next launch | A nonblocking recovery panel lists unfinished takes, offline volumes and safe actions. A missing drive does not block a new take on a healthy volume. |
| Handoff | Show file closure, media verification and backup as three independent results. Open the folder, inspect gaps, verify a copy or export a redacted report. |

## R1 · Take ownership and responsive control · P0

The native node owns recording state. The app sends intentions and renders acknowledged state. Add a coordinator beside [IsoSession](../../../native/src/edge/IsoSession.cpp). Only the controller commits transitions. Workers return typed events carrying take ID, slot and generation. Reject stale completions. Keep the current shared epoch, silence placement, held-frame behavior and separate preview/relay readers.

| Phase | Entry and exit rules |
|---|---|
| `idle` | Accept a start only after current guards pass. Freeze the armed set and assign a random take ID. |
| `opening` | Reserve a unique folder and recovery record. Open every writer off the controller loop. Only after all are ready, set one epoch, start readers, then arm ISO demand. On fault, cancel or stale routing, close all opened resources and retain evidence. Never present a partial start as recording. |
| `recording` | Publish per-slot progress. A failed slot stays failed. Continue healthy slots. If every writer fails, begin stop with a reason. |
| `stopping` | Capture one stop time, drain in parallel and publish each outcome. A repeat stop joins this operation. Block new takes and conflicting routing. |
| `closed` | Every expected file finalized with positive size and the final manifest was committed. Media warnings and unexpected early stops remain visible. |
| `incomplete` | Open failed, a required file failed, a worker timed out or the final manifest failed. Identify affected artifacts. Permit a new take only after old writers and resources are isolated or released. |

Maintain the last terminal summary until the next accepted take. Stop during opening cancels safely. Leave, quit, parent EOF and engine loss enter the same stop path. On loss of control, disable all Comms transmission immediately, including latched sends, before any drain. Ordinary key release keeps its existing latch behavior. Do not silently rejoin, restart recording, overwrite a file or continue recording indefinitely after the app exits.

**Proposed timing contract.** Emit state every 500 ms during transitions and recording. Under injected stalls, a reading client receives state and stop acknowledgement within one second. Warn after five seconds without expected progress. At 30 seconds of blocked open, write or finalization, mark that worker timed out and isolate it. Healthy workers must close within 30 seconds of stop. Return a terminal result or an explicit incomplete outcome within 60 seconds, inside the current 90-second command budget. Use a monotonic clock. A deadline is a failure signal, never proof a resource was released.

- Move open, volume probes, journal writes, finalization, joins and pipe writes off the controller. Coalesce stale state snapshots. Preserve ordered command results in a bounded queue. If a client stops reading, stop accepting new work before exhausting capacity, retain the terminal outcome on disk and keep capture independent of stdout.
- The existing two-second encoder drain does not bound Media Foundation calls. Use a supervised helper per ISO for blocking encoder and file work if a bounded cancellation test fails. Never detach a thread holding session objects or force-kill the shared node to clear one writer. Validate helper cost at eight sources before adopting it. Attach each helper to a private job, pass only its required handles and keep Zoom credentials out of the helper.
- Replace the app's unconditional 20-second kill during save. Keep the window in a waiting state while progress is available. On a broken control link, show “Status unknown” and offer recovery after ownership ends. Never infer success from process exit.

## R2 · Progress, overload and disk preflight · P0

Separate last camera arrival, real isolated audio, synthesized silence, frames submitted, encoder backlog, last observed byte growth and last verified playable endpoint. Use elapsed milliseconds relative to the take, 64-bit counters and explicit unavailable values. Never label buffered samples as persisted. A growing file can still contain silence or held pictures.

- Sample writer heartbeats outside the encoder call. Check file growth on a separate bounded worker. Distinguish a failed probe from a stalled write. An unchanging size alone can trigger an investigation warning, never process termination. Detect a hung call from its start time and missing completion. Track input loss, audio packet loss, encoder drops, longest ring drain gap and queue high-water marks independently.
- Preserve the four-frame input ring and existing backlog bound as baseline. Measure each stage before adding queues. Any new queue needs a byte limit, a drop policy with counters and a full-load memory test. Never block Zoom callbacks on disk, preview, relay or recovery work.
- Preserve the existing five-second first-video and three-second stale-video warnings. Muted guests can send no audio. Do not declare a writer dead on that evidence. Separate known camera-off, missing raw media, room move and unavailable identity from encoder failure. Open and close a timestamped gap for each interruption.
- Keep existing hard guards, including active raw media, settled room, armed and present guests, writable destination and minimum capacity. Add planned minutes and reserve. With no plan, retain current start behavior and show “Duration unchecked”. A production rehearsal requires a plan.

**Proposed capacity model**

```text
B = sum of configured video and audio bits per second for armed ISOs / 8
R = max(2 GiB, operator reserve, 60 seconds × B)
planned minimum = max(10 minutes × B, R + ceil(1.25 × B × planned seconds))
usable seconds = floor(max(0, free bytes − R) / max(B, recent aggregate bytes per second))
```

Use checked integer arithmetic, round required bytes up, and distinguish GB from GiB. Omit the observed term until a full 60-second sample exists. At eight default ISOs, B is 18,192,000 bytes/s. Two hours need 163,728,000,000 bytes including margin, plus the default 2 GiB reserve, about **165.9 GB total**. Account for other writers on the same volume separately. Recheck free space at start and every five seconds. Block a specified plan that does not fit. Show an urgent warning below ten usable minutes, at the reserve and on lost volume access. Default to operator-controlled stop. Automatic stop requires a separately approved policy and successful reserve drills.

**Rehearsal.** Use a unique disposable folder on the chosen volume and a separate explicit rehearsal action. Test 30 seconds of sustained writes at the planned aggregate rate plus 25%, then 60 seconds of the exact concurrent encoder, preview and relay load. Use generated media for the local probe. Any live test requires the operator to start it intentionally. Report observed throughput, stalls, drops, encoder selection, CPU, GPU and memory. Invalidate the result on changes to armed set, destination, bitrate, format, encoder, relay, driver or build. Block failed probes for production qualification. Surface software fallback before going live and require a successful run at that load. Never silently reduce count or quality.

## R3 · Participant continuity and Comms · P0

[The engine](../../../native/zoom-engine/engine/main.cpp) already emits `persistent_id`. [ZoomEngineClient](../../../native/src/modules/ZoomEngineClient.cpp) parses it, but [EdgeController](../../../native/src/edge/EdgeController.cpp) currently passes only ID, name and self status into the subscription book. Validate availability, uniqueness, scope and behavior across real Zoom accounts, guests and rooms first. Keep the raw value in memory. Do not expose it in UI state, manifests or diagnostics.

1. Continuous membership under the same current ID with no contradictory evidence keeps the slot. A rename changes the label only. Preserve the original filename.
2. After a departure, room transition or ID change, automatically resume only on a unique, validated same-meeting identity match. Treat missing, conflicting, duplicate or recycled identifiers as unresolved. Until real-world validation passes, require confirmation after any discontinuity. Display names may suggest candidates but cannot authorize a rebind.
3. Hold the last approved picture and fill silence while pending. Gate ISO, preview, relay and Comms consistently. Invalidate prior callback generations, reset both ring cursors and reject stale audio as well as video. Resume only after a fresh mapping is acknowledged. Never carry a keyed or latched talkback assignment into an uncertain identity.
4. Offer “Confirm returning guest” with previous label, candidate, slot and gap time. Bind confirmation to the take, slot, roster revision and candidate. Reject a stale click or a guest already assigned elsewhere. Cancel keeps the gap open. A different person requires a new take. Journal the choice and gap bounds.
5. During a real meeting, verify the virtual mic initializes before any unmute, stays silent to the room, and fails closed on device loss. Verify channel recipients, ducking, host loss, key release, room moves and isolation of guest audio. A failed talkback check disables Comms for that release profile.

## R4 · Journal and recovery · P0

Use an append-only `take.events.jsonl` beside the existing manifest and a small per-user pending-take index in local app data. Register the index entry and flush the initial journal before opening media. Own the take with an exclusive OS lock. Refuse start if registration fails. Update through a bounded background writer. Record lifecycle events immediately and coalesce progress to one checkpoint per second. Flush at least every two seconds while healthy and on terminal transitions. If the journal falls behind or fails, alert, keep healthy capture running, retain the index entry and report the evidence gap.

Each event has `schemaVersion`, `takeId`, increasing `seq`, `elapsedMs`, `type` and optional `slot` and payload. Persist relative filenames, intended slots, binding generations, gap reasons, media counters and observed size. Keep UTC start for editorial reference. Never store meeting credentials, invitation URLs or permanent account IDs. Keep existing required fields in [manifest.json](../../PROTOCOL.md). Add a versioned `outcome` with stop reason, intended duration, open gaps, failed slots and verification status. Publish by same-directory temporary file and atomic replace. Keep `complete` as a file-closure indicator. A complete but short take needs an explicit interruption warning.

**Startup and manual recovery**

1. Reconcile the local index, known recording roots and an operator-selected folder. An offline disk stays pending. Skip locked sessions. Limit scans to selected roots and reject untrusted paths, traversal and reparse-point escapes. Offer inspection for legacy manifests. A terminal manifest with a stale index should reconcile without duplicating the take.
2. Replay the valid journal prefix. Ignore one torn last line with a visible warning. Stop at an interior error, unsupported schema or sequence gap and retain the original. Inspect MP4 tracks independently, including orphan files and missing manifests. Report each actual decodable video and audio endpoint. Report unknown loss when the interruption time cannot be bounded.
3. Offer Verify, Recover copy, Open original folder and Defer. Use a separate, cancellable worker and an operator-chosen writable destination with space checks. Remux readable fragments to a new temporary file. Require full decode of both tracks before marking a copy verified. Keep partial tracks separately labeled. Never modify, delete or replace originals. Refuse collisions. Validate exclusive ownership again before acting.
4. Repeated scans and retries must be idempotent. Remove a pending entry only after a durable terminal record or explicit operator resolution. If a required media tool is absent or incompatible, show “Verification unavailable”, preserve the files and offer setup guidance. Test an approved local FFmpeg/FFprobe installation first. Bundling tools needs a separate distribution decision.

## R5 · Verified handoff and backup · P1

- Write a separate versioned `take-report.json` with one row per expected slot, codec and actual input/output format, durations, decode errors, loss counters, gaps, marker offsets, SHA-256 and copy status. Preserve the original manifest. Keep canceled, failed and unverified results distinct. Pause background scans and copies during a new take by default.
- Copy closed files to a separate physical destination using temporary names, then reread and compare hashes before publishing. Resume or retry failed copies without touching the source. Warn when two paths share a disk or independence cannot be established. A verified post-take copy protects handoff only. For uninterrupted redundancy, rehearse a second independently powered recorder and verify its feeds, storage and playback.
- Add named markers using take-relative time and UTC. Use a common visible and audible slate at start, middle and end across Edge and Pro. Report offset and drift per pair. Never compare monotonic clock ticks from different hosts directly. Do not automatically retime source files.

## R6 · Protocol and compatibility

All names below are **proposed**. Keep JSON-line framing, correlated `id`, one terminal result per existing command and the current folder layout. Add a capabilities list to state before enabling new controls. Old clients ignore additive fields. The new app must display unavailable features on old nodes. Test both mixed-version directions.

| Interface | Required behavior |
|---|---|
| `recording` state | Add `takeId`, `phase`, `stopReason`, `remainingSeconds`, `reserveBytes`, `warnings[]` and per-stream progress. Retain the existing singular warning. Keep `active` true from successful start through finalization. Explicitly lock routes in opening. Emit zero only for a measured zero. |
| `record-start`, `record-stop` | Preserve final replies. An immediate state event with the operation ID acknowledges acceptance. Accept optional expected take ID for stop. Refuse a mismatch. Duplicate pending commands with distinct IDs share one transition and get individual terminal replies. No silent retries after a lost reply. |
| `record-preflight` | Accept planned minutes, reserve bytes and quick or rehearsal mode. Return a configuration revision and checks with severity, evidence and corrective action. Repeat volatile checks on start. |
| `confirm-rebind` | Require take ID, slot, roster revision and candidate ID. Return the new binding generation or a refusal. |
| `list-recovery`, `verify-take`, `recover-copy`, `backup-take`, `cancel-job` | Use indexed take IDs and validated destination handles. Return a job ID for long tasks. Publish progress and terminal outcome separately from recording state. |
| `mark-take` | Require an active take ID and bounded label. Return the node-measured offset. Exclude free text from support exports by default. |

Example of a stopped take with a writer failure. This is an illustrative fragment of the new state, with unchanged fields omitted.

```json
{
  "type": "state",
  "recording": {
    "takeId": "example-take",
    "phase": "incomplete",
    "active": false,
    "stopReason": "operator",
    "warning": "S2 timed out. Open Recovery to inspect the file.",
    "warnings": [{"code": "writer_timeout", "slot": 2, "elapsedMs": 48120}],
    "streams": [
      {"slot": 1, "state": "finalized", "bytes": 41234567},
      {"slot": 2, "state": "failed", "lastGrowthMs": 18000}
    ]
  }
}
```

## R7 · Release evidence and limits

| Gate | Proposed pass criteria |
|---|---|
| Normal capture | Every armed file decodes as H.264 plus 48 kHz stereo AAC. Correct guests and requested output formats. Zero lost or encoder-dropped frames and lost audio packets. Expected cadence repeats, silence and planned gaps are counted separately. Synthetic encoder backlog peak at most 30 samples. |
| Synchronization | Synthetic absolute paired skew ≤45 ms, first-flash spread ≤40 ms, within-file track duration difference <100 ms and file-end spread <200 ms. Verify first, middle and last slates. Agree live drift limits in advance with production. Missing measurements block qualification. |
| Fault containment | Meet R1 deadlines under independently injected stalls. No unexplained success, wrong guest, orphan helper, blocked healthy writer or mutation of evidence. With at least ten seconds of steady synthetic capture before node termination, target ≤3 seconds missing from either track. Earlier crashes must still be discoverable. Measure power loss separately. |
| Sustained operation | Run one hour and a full planned show with the exact deployment profile. Log per-process private bytes, handles, CPU, GPU and disk latency every five seconds. After ten minutes of warmup, compare first and last ten-minute medians. Investigate growth above 10% or monotonic growth across three windows before passing. Repeat ten start/stop cycles and confirm resources return to baseline. |
| Distribution | Green Windows build and test evidence on the exact commit, scan results reconciled, dependency inventory, trusted signatures, clean install, upgrade, rollback and uninstall. Verify published hashes against the staged candidate after authorized release. |

Store a local evidence record per run with commit, build and installer hashes when applicable, device and driver versions, source count, flags, duration, expectations, observations and pass/fail/untested status. Export an allowlisted support bundle on explicit request. Exclude media, full paths, names, raw commands, authentication data, passphrases, meeting identifiers and tokens. Test redaction with synthetic canaries. Never upload automatically.

## Decisions before production use

| Decision owner | Working default | Required evidence or decision |
|---|---|---|
| Show operator | Warn at reserve. No automatic stop. | Select a reserve after a measured worst-case drain. Approve any autonomous stop separately. |
| Engineering and operator | Require confirmation on an uncertain reconnect. | Demonstrate reliable identity across supported guest types and rooms before allowing automatic matching. |
| Engineering | Test independent writer processes if cancellation fails. | Record stall behavior and full-load overhead. No isolation claim without a passing drill. |
| Production lead | Independent backup for every show. | Define maximum downtime, recoverable tail and live sync drift, plus supported hardware and relay combinations. |
| Release owner | External media tools, manual release, no automatic upload. | Confirm redistribution rights, approved tool versions, signing access and diagnostic retention before shipping. |

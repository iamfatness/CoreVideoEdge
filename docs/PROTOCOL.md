# corevideo-edge control API

`corevideo-edge.exe` is the whole Edge node. It is driven by **JSON lines on
stdin** and answers with **JSON lines on stdout**. Diagnostics go to stderr.
The operator app and `scripts/validate-edge-iso.mjs` use exactly this; so can
any script.

```
corevideo-edge.exe [--config <edge.json>] [--engine <path> | --fake] [--version]
```

`--fake` runs the synthetic meeting engine (`corevideo-zoom-engine-fake.exe`).
Without it the node uses `corevideo-zoom-engine.exe` beside itself.

## Commands (stdin)

Use UTF-8 lines up to 65,536 bytes and read stdout continuously. The node
reserves space for 256 outstanding results. Further input waits for capacity.
Exceeding the line limit ends the control session. A slow reader can miss
superseded states. Correlate replies by string ID, as later commands can finish
while recording operations are pending. A broken control link initiates shutdown.

Every command may carry an `"id"`; the reply echoes it:
`{"type":"result","id":"7","ok":true}` or
`{"type":"result","id":"7","ok":false,"error":"<operator-readable reason>"}`.

| cmd | fields | notes |
|---|---|---|
| `join` | `meeting` (link or ID), optional `passcode`, `displayName`, `sdkJwt`, `userZak`, `onBehalfToken`, `appPrivilegeToken`, `endOtherMeeting` | Joins capture-only: camera off, own mic muted (Comms opens the meeting mic only behind a silent virtual mic; see below). Tokens fall back to `COREVIDEO_ZOOM_SDK_JWT`, `COREVIDEO_ZOOM_USER_ZAK`, `COREVIDEO_ZOOM_ON_BEHALF_TOKEN`, `COREVIDEO_ZOOM_APP_PRIVILEGE_TOKEN`; with no JWT, `COREVIDEO_ZOOM_PUBLIC_APP_KEY` or Pro's public app key. Tokens are never logged and are dropped once sent to the engine. `endOtherMeeting:true` only after a same-account collision, and only because the operator asked. |
| `leave` | | Ends transmission and initiates stop before leaving. Observe the terminal recording phase for file outcomes. |
| `confirm-rebind` | `takeId`, `slot`, `rosterRevision`, `candidateId` | With `capabilities.confirmRebind: 1`, confirm a returning guest in a held slot. Supply the active take ID or the empty string while idle, the displayed roster revision string and a numeric guest ID. Wait for a terminal reply with a fresh `bindingGeneration` or a refusal. |
| `subscribe` | `participantId`, `on` (default true), `slot` (optional, 1..cap; omitted = lowest free), `resolution` (optional: 1080 default, 720, 360), `fps` (optional: 0 = as Zoom sends (default), 30, 60) | Video at the requested Zoom feed + isolated audio. A named `slot` is a crosspoint take: a guest routed elsewhere MOVES there (keeping their resolution, rate and ISO arm), and whoever held the slot is REPLACED. Refused past the cap, for an out-of-cap slot, for other resolutions/rates, for this node itself, and when the move or replacement would touch a slot whose ISO is recording (or to turn off such a source). |
| `set-resolution` | `slot`, `resolution` (1080, 720, 360) | Re-subscribes that slot at the new Zoom feed (an unsubscribe then a subscribe). Refused while that slot's ISO is recording. |
| `set-fps` | `slot`, `fps` (0, 30, 60) | The slot's output rate: its ISO file and its SRT feed (0 paces SRT at 30). Zoom cannot be asked for a frame rate; 0 records as the guest sends. Refused while that slot's ISO is recording; an SRT feed restarts at the new rate. |
| `unsubscribe-slot` | `slot` | Frees a slot (typically one held for a guest who left). Refused while that slot's ISO is recording. |
| `iso` | `slot`, `on` | Whether the subscribed source gets an ISO. Fixed while recording. |
| `set-record-folder` | `path` | Not while recording. |
| `set-file-prefix` | `prefix` | Not while recording. |
| `record-start` | | Requires Engine On, confirmed active raw media and a settled room. Requires a writable folder with at least 2 GiB and ten minutes of capacity at this load, and at least one armed ISO. All armed guests must be present. All files open or none do. |
| `record-stop` | optional `expectedTakeId` | Refuses a mismatched ID. Finalizes files in parallel and rewrites `manifest.json`. Returns `ok:false` if any file failed to finalize or the final manifest could not be written. Check `recording.active` and the streams before retrying. The take can be stopped even when saving failed. |
| `engine` | `on` (default true) | Engine On: `true` asks Zoom for raw media (and asks the host for record permission when this account lacks it); `false` releases it. Refused off while recording. Applies when next in a meeting if sent before joining. The routing is re-sent automatically when raw media returns. |
| `set-feeds` | `mode` (`off`/`ndi`/`srt`), `srtHost`, `srtBasePort` (10000), `srtLatencyMs` (120), `srtSoftware`, `srtPassphrase` | Live feeds of every routed slot to CoreVideo Pro. NDI source `CoreVideo Edge <node> S<n>`; SRT caller to `srtHost:srtBasePort+n-1` (Pro's SRT input listeners). The passphrase is never logged or published. Refused with the reason when the NDI runtime or FFmpeg is missing. |
| `set-record-format` | `height` (1080 or 720) | 16:9 at that height. Not while recording. The frame rate is per slot (`set-fps`); a non-zero `fps` here is refused. Constant 30/60 snaps every frame to the grid; repeats and skips are counted. |
| `comms-key` | `slot` (0..15) + `on`, or `all:true` + `on` (ALL CALL); optional `leaseMs` (0..60000) | Talkback: hold a channel's talk key. With `leaseMs` the hold drops by itself unless re-sent within that time (re-send while held). See [Comms](#comms-zoom-talkback). |
| `comms-release-all` | | Every held key and ALL CALL up; latches stay. Never refused. Shutdown also clears latches. |
| `comms-private` | `on` (bool) | Mic mode shared with CoreVideo Pro ("Private comms"). Edge always joins capture-only, so it is always private: accepted, changes nothing, state reports `private: true`. Turning it off is never refused. |
| `comms-latch` | same two shapes as `comms-key` | Latch a channel (or every channel) keyed. |
| `comms-assign` | `slot` (0..15), `participantId`, `on` | Put a person on / take them off a talkback channel. |
| `comms-mic` | `device` (name; `""` = system default) | The station microphone. |
| `comms-sidetone-out` | `device` (name; `""` = system default) | Where the operator hears their own voice. |
| `comms-sidetone` | `on` | Sidetone on/off. |
| `comms-tone` | `on` | 700 Hz test tone REPLACING the mic inside the live chain. |
| `comms-gain` | `db` (whole number, -20..20) | Mic input gain. |
| `state` | | Publish a state line now. |
| `quit` | | Stops any take, leaves, exits. End of stdin does the same. |

## State (stdout)

`{"type":"state", ...}` on every change (at most 4/s, 2/s while recording).
**A key is absent until the node has observed its value.** Nothing is
estimated or defaulted for display.

```jsonc
{
  "type": "state", "seq": 41, "version": "0.1.0", "engineKind": "zoom" | "fake",
  "phase": "idle" | "starting-engine" | "authenticating" | "joining" | "in-meeting" | "leaving" | "failed",
  "error": "...",                     // why the last join failed / the meeting ended
  "canEndOtherSession": true,         // only after a same-account collision
  "meetingId": "81234567890",
  "displayName": "CoreVideo Edge - EDGE-01",
  "maxSubscriptions": 6,
  "recordFolder": "D:\\EdgeISO", "filePrefix": "edge01",
  "configErrors": ["..."], "configWarning": "...", "engineWarnings": ["..."],
  "engineSilentMs": 12000,            // engine heartbeat missing > 10 s
  "rawMedia": { "active": true, "reason": "..." },   // as reported by the engine; during a breakout move the node sets {active:false, reason:"moving_rooms"} until the new room re-arms
  "participants": [                   // absent until the first roster
    { "id": 16778240, "name": "Alice", "videoOn": true, "talking": false, "muted": true,
      "host": false, "self": true,    // self: this node
      "slot": 1, "iso": true,         // only when subscribed
      "received": { "width": 1920, "height": 1080, "msSinceFrame": 400, "receiving": true } }
  ],
  "subscriptions": [ { "slot": 1, "participantId": 16778240, "name": "Alice", "present": true, "iso": true, "fromConfig": false,
                       "resolution": 1080,                          // the Zoom feed this slot asks for
                       "fps": 0,                                    // ISO + SRT rate: 0 = as Zoom sends, 30, 60
                       "zoom": { "granted": 720, "refused": 1080, "refusedCode": 12 } } ],  // what the SDK accepted
  "recording": {
    "active": true, "startedUtc": "2026-11-08T22:01:05.123Z", "elapsedMs": 61000,
    "sessionDir": "D:\\EdgeISO\\edge01-20261108-220105",
    "warning": "...",                 // disk, raw media not granted, take stopped by the meeting
    "streams": [ { "index": 1, "slot": 1, "name": "Alice", "participantId": 16778240,
      "path": "...\\ISO-01-Alice.mp4", "state": "opening|recording|finalizing|finalized|failed",
      "videoFrames": 1830, "videoLost": 0, "videoDropped": 0, "heldRepeats": 0, "encoderBacklogPeak": 1,
      "audioSamples": 2880000, "silenceSamples": 96000,
      "audioLostPackets": 0, "encoder": "hardware|software",
      "width": 1920, "height": 1080,  // last frame actually received
      "msSinceVideo": 20, "msSinceAudio": 15, "warning": "...",
      "bytes": 412345678 } ]           // on-disk size, present once the file is finalized
  }
}
```

- `received` comes from the engine's frame beacons (about 1/s per source):
  the size Zoom is actually delivering, not the size requested.
- `videoLost` counts ISO arrivals the engine's 4-frame ring overwrote before
  Edge read them. Zero is the expectation; anything else is a defect.
- `videoDropped` counts frames the writer refused because the encoder already
  held more than 60 unwritten samples, or because the write queue was full
  (hard memory bounds). Zero is the expectation; anything else also shows as
  the stream's `warning`.
  `encoderBacklogPeak` is the most samples the encoder ever held unwritten.
- The ring reader hands each ISO's media to its writer through a queue of
  `writeQueueDepth` pictures (one second plus one at the capture rate), so a
  Media Foundation write stall of up to a second loses nothing.
  `writeQueuePeak` is the most pictures ever waiting. Audio over four seconds
  behind is written as silence of the same length and counted in
  `audioLostPackets`.
- `heldRepeats` counts re-queues of the last frame while a camera was off or
  stalled (once a second, so the video track keeps advancing). They are not
  frames and are not in `videoFrames`.
- Nodes with `capabilities.recordingLifecycle = 1` expose `recording.phase`
  (`idle`, `opening`, `recording`, `stopping`, `closed` or `incomplete`),
  `busy` and, after an accepted start, `takeId`. Older clients still see
  `active` from capture start through drain. Treat opening and stopping as
  locked even if `active` is false. An absent phase on older nodes means
  use the legacy active flag. Never infer successful closure from process exit.
- `record-start` replies after the all-ready barrier or cleanup. Duplicate
  requests during opening join the same start. A start during capture or drain
  is refused. Stop during opening cancels that start. Up to 64 concurrent
  requests per operation share the result. While pending, `operationId` echoes
  the most recent command ID when present. `stopReason` records the cause. A forced `stopping` snapshot
  acknowledges receipt. Command results remain terminal. The elapsed capture
  clock freezes at the first stop. During opening and stopping, `transitionMs`
  tracks time in that phase. Check stream states and warnings after five seconds.
- `writerHeartbeatMs` measures the age of the last finished ring drain in
  the writer process. A 5 s delay warns. At 30 s without progress the node
  fails that slot and requests termination of its private job. A confirmed
  exit is required before reusing resources. This does not bound a stalled
  volume or journal operation.
- `worstMs` contains maximum read, conform, videoWrite, audioWrite, drain
  and gap durations, with finalize when measured. `observedBytes` and
  `msSinceGrowth` come from asynchronous file probes. `probeFailed` means
  growth could not be measured. Only closed files have a final `bytes` value.
  These measurements do not establish playability. `recording.warnings`
  collects take and slot warnings alongside the legacy singular fields.
- After `record-stop`, `recording.streams` keeps the finished take's final
  health until the next take starts. The manifest sets `complete` only when all
  writers finalized nonempty files, released ownership and the queued journal
  writes finished without a reported fault. Check per-stream warnings for missing
  camera frames, lost packets or dropped frames even when complete.
  A silent guest alone does not cause a warning.
- During recording, the node refreshes the disk estimate every five seconds.
  Low space warns the operator. It does not automatically end a take.
- If multiple guests share a name, automatic config selection waits for a
  unique match. After a gap, even the same ID or label requires explicit review.
  Held subscriptions report confirmationRequired, gapReason and gapMs.
  Talkback holds and latches clear and new sends are blocked during uncertainty.
  Confirmations expire on a roster or take change, contradictory identity evidence,
  or five seconds without a fresh engine mapping for both audio and video.
  A mapping acknowledges the route. Check received media separately.

## New state fields (v2)

- `engineOn` (bool): the operator's Engine On choice. `rawMedia.active` is what
  the engine reports; the two differ while the host has not granted yet.
- `waitingRoom: true` while `phase` is `joining` and Zoom holds this node in
  the meeting's waiting room. The 90 s join timeout does not apply while the
  host has not admitted the node; `leave` cancels the join.
- `movingRooms: true` while Zoom is moving this node between breakout rooms (or
  reconnecting). The take continues with held frames and silence. Confirm the
  returning guests individually on Routing after checking the new roster.
- `recordFormat`: `{ "width": 1920, "height": 1080 }` (the rate is per slot: `subscriptions[].fps`).
- `subscriptions[].zoom`: what the SDK's `subscribe()` accepted, from the
  engine's `video_subscribe` lines. `granted` is the tier it accepted; the
  engine falls back 1080 -> 720 -> 360 when a tier is refused, and then
  `refused`/`refusedCode` name the last refusal. `failed: true` = no tier was
  accepted. Absent until the engine reports. A granted 1080 with
  `received.height` 720 means Zoom is SENDING 720p on an accepted 1080p
  subscription (the guest's camera, client or HD settings, or Zoom's choice),
  not that Edge asked for less. Each outcome is also logged as
  `[zoom-subscribe]` in the node log.
- `previewDir`: folder holding one preview file per routed slot (below).
- `participants[].received.fps`: frames per second measured over the last
  second from the preview reader (absent until measured).
- `participants[].received.audioDb`: peak level of that guest's isolated audio
  over the last ~100 ms, dBFS (absent until any audio has been measured).
- `recording.streams[]`: `cadenceRepeats`, `cadenceSkipped` (constant-rate
  formats only).

## Feeds state

`feeds: { "mode": "off|ndi|srt", "srtHost", "srtBasePort", "srtLatencyMs",
"srtEncrypted": bool, "srtSoftware": bool, "srtReservedForIsos": bool, "slots": [ { "slot", "target" (NDI name or SRT URL with
the passphrase redacted), "state": "starting|waiting|sending|stopping|failed",
"framesSent", "framesSkipped" (delivered by Zoom, superseded before they could
be sent), "audioSeconds", "receivers" (NDI: connected receivers, measured by
the sender), "connected" (SRT: Pro's listener reached), "error" } ] }`.

A stopping slot cannot start a replacement until its old sender exits. An SRT
slot reports `encoder` (nvenc or libx264) only after connection and
`discardedAudioFrames` counts stereo sample frames evicted from the bounded
audio queue or cleared before reconnecting to avoid sending old audio
alongside a new picture. `droppedVideoSlots` counts picture slots the pacer
skipped after a stall longer than 2 s; shorter stalls are caught up with
repeats of the latest picture so the video keeps pace with the audio.
SRT video is BT.709 limited range and labelled as such. These counters describe the sender. Verify actual receivers separately.

Nodes publishing `srtSoftware` accept it as a boolean on set-feeds. True uses
libx264 to reserve hardware sessions for ISO recording. False (default) is
automatic: libx264 while hardware ISO encoding is configured and any ISO is
armed, otherwise NVENC, then libx264 if NVENC cannot open. Consumer GPUs cap
encoder sessions, and NVENC feeds opened first pushed ISOs onto the software
encoder. `srtReservedForIsos` is true while automatic SRT is on the CPU for
that reason. The choice changes only while no take is running, and a change
restarts the SRT feeds. Omission preserves the prior choice.
Use the Pro hostname, IPv4 or bracketed IPv6 address without a URL, port or query.
Updating settings restarts the feeds. Rehearse the exact profile again.

The node launches a relay child for each slot, with a dedicated Windows job
and one unnamed shared-memory channel. FFmpeg belongs to that job. The child
publishes its own progress. Five seconds without progress marks the feed
stalled. Ten seconds triggers job termination. A stop requests graceful exit
for one second before termination. Confirm the job is empty before replacing
a sender. Unconfirmed exit locks the affected slot until the node restarts.
This watchdog is independent of ISO writers and does not itself prove delivery.

SRT feeds are 1920x1080 H.264 at 30 or 60 fps plus AAC 48 kHz stereo in MPEG-TS,
studio range. A guest with their camera off is sent as black (after 1 s) so
their audio still reaches Pro. The SRT passphrase may use letters, digits and
`- _ . ~ ! * + , : @` (it travels in the SRT URL). NDI feeds pass the source size and
rate through as I420 (studio range) with planar float audio, plus per-frame
metadata `<corevideo_edge guest="..." zoom_id="..."/>`.

## Comms (Zoom talkback)

The talkback station of ZComms, inside this node's Zoom engine (design:
`docs/superpowers/specs/2026-11-09-comms-design.md`). 16 Zoom talkback
channels in the meeting; each eligible guest is auto-placed on their own
channel, so a channel's key talks to a named person; ALL CALL keys them all.
It needs this node's Zoom account to be **host or co-host**, and guests on
the Zoom desktop/mobile client (the web client cannot receive talkback). Video,
ISO and feeds never depend on it.

**Commands** (table above). All are refused with `"Join a meeting first."`
outside a meeting, and a key/latch ON is refused with `"Comms is not
available: <reason>"` while `comms.available` is false. Releasing a key or a
latch (`on:false`) is never refused. `comms-assign` with `on:true` is refused
for someone not in `comms.roster` and for a `talkback:false` person, with the
reason (web client, rejoin on the desktop or mobile app). Anything the node
cannot judge is the engine's call and shows up in the state (`log`, cells).

**State.** `comms` is absent until the engine reports, and removed whenever
the engine stops (leave, failure). Up to 10 updates/s from the engine, only
while something changed; the node publishes it with its normal state cadence.

```jsonc
"comms": {
  "available": true, "reason": null,      // reason: why not, operator text (null when available)
  "lamps": {"link":true,"meetingMic":true,"channel":true,"tx":false},
  "room": null,                           // station's breakout room name, null = main (always null this slice)
  "channels": [ {"slot":0,"label":"Ana","listeners":1,"ready":true,"keyed":false,"latched":false,
                 "room":null,"reachOk":1,"reachDark":0} /* ... 16 entries, slot 0..15 */ ],
  "roster": [ {"participantId":16778240,"name":"Ana","talkback":true,"room":null,"channels":[0]},
              {"participantId":16779264,"name":"Wes","talkback":false,"room":null,"channels":[]} ],
  "mic": {"device":"Microphone (USB Audio)","devices":["Microphone (USB Audio)","Headset Mic"],
          "peakDbfs":-31,"gainDb":0,"sidetone":true,
          "sidetoneDevice":"Headphones (USB Audio)","sidetoneDevices":["Headphones (USB Audio)","Speakers"],"tone":false},
  "stats": {"framesSent":5120,"channelSends":880,"underruns":0,"sendErrors":0},
  "log": ["21:40:02 requesting 16 talkback channels", "21:40:03 station up -- 16 channels",
          "21:40:08 Ana -> CH 1", "21:40:15 audio flowing into CH 1"]   // latest last, up to 50
}
```

- `reason` (when `available` is false), most fundamental first:
  `"Not in a meeting."`, `"Talkback is unavailable: the Zoom SDK returned no
  talkback controller."`, `"This meeting does not support Zoom talkback."`,
  `"Make this account host or co-host to bring talkback up."`,
  `"Zoom refused talkback: <SDK text verbatim>"`, or a `"Talkback is silent:
  ..."` sentence when the mic rule keeps this node's meeting mic muted (no
  raw-data licence, the virtual mic never initialised or was dropped). While channels are still
  forming `available` is true and `channels[].ready` false.
- `lamps.link`: in the meeting. `lamps.meetingMic`: this node's meeting audio
  is open (talkback is ACCEPTED but SILENT while it is closed: ZComms delivery
  law 1). `lamps.channel`: any channel ready. `lamps.tx`: a keyed channel has
  at least one confirmed listener.
- `channels[].label`: the person's name when exactly one (eligible) person is
  on or assigned to the channel; `null` for a group or an empty channel.
  `listeners`: CONFIRMED members (Zoom's join callback, or ALREADY_EXIST).
  `keyed`: the engine's key mask (held, ALL CALL or latched) -- a cell never
  shows on air unless this is true. `reachOk`/`reachDark`: members reachable
  from the station's room / present in another room (this slice is not
  breakout-aware: `reachDark` is 0 and `room` null).
- `roster`: everyone in the meeting except this node. `talkback:false` = the
  participant's client cannot receive talkback (web client); they are never
  invited. `channels`: the slots they are on, confirmed OR assigned and not
  yet confirmed (so an assignment shows at once, ahead of Zoom's answer).
- `mic.peakDbfs`: capture peak, whole dBFS, pre-PTT (it moves while not
  talking so gain can be set); `null` while the mic chain is not running
  (no channels yet, or the device cannot be opened -- the reason is in `log`).
  `devices`/`sidetoneDevices`: as enumerated (every 5 s). `device`: the
  device in use, or the one asked for while it is not open.
- `stats.framesSent`: 20 ms frames the TX pacer handed to the channel bank;
  `channelSends`: frames Zoom ACCEPTED into a channel (keyed channels only);
  `underruns`: pacer ticks with no frame; `sendErrors`: refused sends. Counters
  are what the engine knows, not what reached ears.

A held key ends when the app releases it, when its `leaseMs` runs out, or when
the node's control client goes away: stdin closing (the app quit or died)
makes the node clear all latches, release held keys and turn off the test tone
before waiting for recording to finish. Quit and leave use the same sequence.
Ordinary key release continues to preserve latches.

**The station's microphone.** Comms opens this node's meeting mic (talkback
is silent while it is muted) only behind a never-fed virtual mic, so the room
hears nothing, and only for a capture-only join with the raw-data licence.
The mic is unmuted only AFTER Zoom confirms the virtual mic is initialised. If
that never happens (5 s), or the virtual mic is ever dropped, the mic stays /
goes muted for that meeting: `available` is false with `reason` saying why
(e.g. `"Talkback is silent: the silent virtual mic never initialised ..."`),
`lamps.meetingMic` is dark, and the event is in `log`. The real microphone is
never open to the room.

**Engine lines** (between the node and its engine; apps never send these --
the node relays): P2E `comms_key {"slot":0..15|"all","on":bool[,"lease_ms"]}`,
`comms_release_all {}`,
`comms_latch` (same), `comms_assign {"slot","participant_id","on"}`,
`comms_mic {"device"}`, `comms_sidetone_out {"device"}`, `comms_sidetone
{"on"}`, `comms_tone {"on"}`, `comms_gain {"db"}`; E2P `comms_state` with the
object above in snake_case (`meeting_mic`, `reach_ok`, `participant_id`,
`peak_dbfs`, `gain_db`, `sidetone_device(s)`, `frames_sent`, `channel_sends`,
`send_errors`, plus `"cmd":"comms_state"`). The node only re-keys it.

## Preview frames (for the Monitor)

The node publishes a small live picture of every routed slot so the operator
app can draw the Monitor without touching Zoom or the engine. One file per
slot, memory-mapped, portable (Windows file mapping / POSIX `mmap`):

`<previewDir>/slot-<N>.cvp` (N = 1..8), created when the slot is routed,
retired on unroute or participant change. Release invalid mappings even if the
same pathname already exists again. Windows may defer removal of a cleared,
renamed file until cleanup after unmapping. Treat a stopped heartbeat as
"not publishing". Little-endian, fixed size:

| Offset | Type | Field |
|---|---|---|
| 0 | char[4] | magic `CVEP` |
| 4 | u32 | version = 1 |
| 8 | u32 | `seq`: odd while the node is writing; read when even and unchanged across the read |
| 12 | u32 | width (480) |
| 16 | u32 | height (270) |
| 20 | u32 | stride in bytes (width x 4) |
| 24 | u32 | source width (what Zoom delivered; 0 until the first frame) |
| 28 | u32 | source height |
| 32 | u32 | frames received since the slot was routed |
| 36 | i32 | measured fps x 100 over the last second (-1 until measured) |
| 40 | i32 | audio peak dBFS x 100 over the last ~100 ms (INT32_MIN until any audio) |
| 44 | u32 | participant id currently bound to the slot |
| 48 | i64 | node steady clock ms when this header was last written (heartbeat, ~15 Hz) |
| 56 | i64 | node steady clock ms of the last NEW frame (0 = none yet) |
| 64 | u8[stride x height] | picture, BGRA8 premultiplied (A = 255), letterboxed into 16:9 with black |

The app shows a frame only after the first frame arrived (`frames > 0`), and
computes "last frame N s ago" as `heartbeat - lastFrame`. If the heartbeat
itself stops advancing for > 2 s, the node is not publishing and the tile says
so. Nothing in this file is estimated.

## Engine side

Edge speaks CoreVideo Pro's engine protocol (`native/zoom-engine`,
`shared/engine-ipc.h`) plus one join field, `"capture_only":true`, and the
`comms_*` lines above (see `native/zoom-engine/README.md` deltas 1, 7, 8). Per subscribed slot it sends
`subscribe` (resolution 2 = 1080p, 1 = 720p, 0 = 360p, from the slot's
`resolution`), `subscribe_audio` with
`isolate_audio:true`, and during a take `iso_video` with the take's ring epoch.

### Take evidence

The Windows node exclusively owns the take through a hidden `.take.lock` file. Presence alone does not show ownership. A per-user pending entry in Local App Data under `CoreVideoEdge/pending` records the take ID and absolute directory. The node registers the take and flushes the first event before opening ISOs. A failed or delayed journal retains the pending entry even when the files close.

The append-only `take.events.jsonl` contains schemaVersion 1, takeId, consecutive seq starting at 1, elapsedMs, type, optional slot and payload. Registration records relative names and intended slots. A started event supplies UTC. Checkpoints contain observations only. Binding and gap events mark changes. Stopping precedes closed or incomplete. An interrupted stream can have no terminal event.

The manifest adds takeId and a versioned outcome with failedSlots, openGaps and verification. The final outcome includes elapsedMs, stopReason and three peak timings before the terminal event. The priorWorstQueueMs measurement ends when the writer begins work, priorWorstFlushMs covers serialization through flush, and priorWorstCommitMs covers the full time from submission through flush. Maxima can refer to different events. Coalescing checkpoints retains the oldest pending submission time. A commit taking over two seconds keeps the take pending, even if the write itself was faster. A journalWarning of flush-delayed or write-failed requires inspection. The terminal event includes the same timings and identifies the slowest write and end-to-end update by priorSlowestSeq and priorSlowestCommitSeq. If the terminal write itself fails or exceeds two seconds, the node retains the pending entry and attempts to invalidate the manifest before releasing the lock. Inspect both records together. Only a complete manifest with a matching closed journal and valid prefix supports a closed classification. File closure cannot certify playability. A timed-out command returns failure and phase incomplete. While busy is true keep routes locked and wait for ownership to end, even after receiving that reply.

### Recovery discovery

When capabilities.recoveryCatalog is 1, list-recovery returns a recovery object in the correlated result. An optional absolute local root selects a take folder or its immediate parent. Otherwise the node checks the configured recording folder. The per-user pending index is included in both cases. The node skips active owners, rejects redirecting paths and does not follow journal paths to find media. The desktop scans on startup and after take ownership ends. Starting a new take cancels discovery.

The result contains takes, skippedLocked, rejected and truncated. A take counts as locked while its lease is in use or an ISO still has a conflicting writer handle, even after node exit. Retry discovery after release. Each item has directory, indexed and status. Status can be incomplete, unavailable, identity-conflict, legacy, orphan or closed. Items can include takeId, files, slots, manifest, temporaryManifest, events, lastEventMs and warning. A torn tail or malformed event ends replay at the valid prefix. lastEventMs describes a journal observation only. A closed take still needs media verification. Defer changes only the current selection.

The reader limits a scan to 128 take entries, 2048 children per directory, 32 ISO files per take, 64 KiB per event and a 1 MiB final response. A partial list is flagged. Only one scan runs at once and a 45 s deadline returns an error without granting file access.

### Editorial markers and verified handoff

With capabilities.markers equal to 1, mark-take requires the active takeId and a label of 1 to 80 ASCII letters, digits, spaces, dots, dashes or underscores. The correlated result includes elapsedMs measured against the recording epoch. A successful reply means queued. Check the journal for persistence. Each marker has elapsedMs and UTC. Use up to 1,024 markers per take. Keep personal and credential data out of marker labels.

With capabilities.backup equal to 1, backup-take requires a closed catalog takeId and an existing local destination outside the source. The job uses the media job protocol and adds the copying state. Each ISO must decode and the byte-for-byte copy must match the source SHA-256 after a separate read. Retry to recheck matching files and copy missing files. A mismatch, unreadable source, changed inventory or existing different report prevents a verified outcome. Cancellation or a new take stops work at the next cancellation point. No original is modified.

A completed handoff includes take-report.json with file hashes, decode results, track endpoints, available input dimensions, loss counts, gaps, markers and observed disk relationship. The report contains private editorial labels and filenames. Keep it out of support bundles. Shared or unknown disk location requires another destination or investigation. Separate Windows disk numbers do not prove independent power, storage or capture. Always rehearse a second recorder.

### Verification and recovery copies

With capabilities.mediaJobs equal to 1, first call list-recovery. Use a returned takeId with verify-take or recover-copy. Legacy and orphan selections use temporary inspection IDs. Refresh after any change. An inaccessible drive, ambiguous ID, missing ownership evidence on a registered take, active writer or redirected path prevents work.

For recover-copy also provide destination, an existing local folder outside the original take. Ensure there is room for every file plus headroom. The node creates a new temporary file for each ISO, remuxes the streams and decodes the result before publishing under the original leaf name. It refuses collisions. Already verified and published files survive a later failure or cancellation. Choose a fresh folder to retry. This is a playback copy, not an independent backup.

The node can repeat the last terminal snapshot across scans. Only attribute it to the catalog entry that started the matching jobId, operation and takeId. Clear the association on a new scan or submission, including a rejected retry. On recover-copy, verified refers to the published copy. Read each file's source and copy tracks separately. A decodable copy cannot establish the intended duration or completeness of the original.

The immediate result contains jobId. The separate mediaJob state shows operation, takeId, jobId, status, optional current file, completed files and a message. Running phases are queued, decoding, remuxing and checking-copy. Terminal outcomes are verified, partial, failed, cancelled or unavailable. Use cancel-job with the current jobId. Wait for terminal state before retrying. Recording takes priority and cancels background work.

Each source and copy result reports tracks with probed format, decoded flag, frame count, startUs, endpointUs and durationUs when observed. Each endpoint comes from the last decoded presentation timestamp plus duration. The duration spans first presentation to final endpoint, including any timeline gaps. A partial decode reports only the observed span. A failed track may include a failure code. The codes launch, wait and pipe describe process handling. Codes deadline, no-progress and cancelled describe a stopped operation. Decoder failures use decoder-error or decoder-exit. Invalid-output, truncated-output and no-frames indicate unusable measurements. Tool output stays private. An interrupted take can pass decode and still have missing time. Files with no readable tracks or a missing audio or video track cannot pass. The original journal and manifest stay unchanged.

Install a trusted matching pair of FFmpeg and FFprobe 8 executables separately and set COREVIDEO_FFMPEG_DIR to their absolute local bin directory before starting Edge. Use the installed binaries directly, outside any recording folder. Launchers and symlinks are unsupported. Missing or incompatible tools produce Verification unavailable. No third-party media executables are bundled.

### Storage plan

With capabilities.storagePlan equal to 1, record-preflight accepts mode quick, plannedMinutes and reserveBytes. Values are whole nonnegative numbers. Zero minutes leaves duration unchecked and preserves the existing ten-minute and 2 GiB start guards. A specified plan adds 25 percent to the configured media rate over the requested duration plus the greatest of 2 GiB, one minute at configured rate or the requested reserve. The state includes storagePlan defaults from edge.json. Record displays usable minutes and separates decimal GB from binary GiB.

With capabilities.sustainedStorage equal to 1, mode rehearsal requires positive plannedMinutes. The device check writes ten batches per second for 30 seconds at 125 percent of aggregate configured rate rounded up to 4 KiB blocks. Each write must flush before the next 100 ms deadline. A unique disposable folder holds the scratch file. The result reports bytesWritten, elapsedMs, worstWriteUs and missedDeadlines. The timeout is 45 seconds. Changing the profile or starting a take cancels the probe. The storage result always has encoderVerified false. Complete the generated load test separately.

Quick mode checks the armed set and current media access, flushes a small disposable file and reads capacity off the controller. The result and state include preflight with configurationRevision, fits and checks containing severity, evidence and action. A change of destination, routing, format or relay invalidates the report. This check cannot authorize a production profile. A sustained rehearsal is a separate gate.

Record-start accepts the same numeric fields and optional configurationRevision. Pass the planned values again on start. The node checks the active configuration, repeats volatile storage checks and refuses an insufficient plan. A start with no overrides uses the configuration file defaults. The final outcome records intendedDurationMs when planned and warns on early stop.

While recording, remainingSeconds uses space above reserveBytes divided by the higher of configured bytesPerSecond or observedBytesPerSecond. The latter is available only after a full minute of measured growth. Missing storage evidence removes the estimate. Check warnings for simultaneous manifest, storage and per-slot issues. Stop remains an operator decision.

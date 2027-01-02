#!/usr/bin/env node
// End-to-end check of a CoreVideo Edge node, driven ONLY through its control
// API (JSON lines on corevideo-edge.exe stdin/stdout) - no desktop, no UI.
//
//   node scripts/validate-edge-iso.mjs                       # fake meeting, 4 ISOs, 20 s
//   node scripts/validate-edge-iso.mjs --sources 6 --seconds 60
//   node scripts/validate-edge-iso.mjs --engine zoom --meeting "https://...zoom.us/j/<id>?pwd=..." \
//        --names "Alice,Bob" --seconds 30                     # real meeting (needs ZOOM_SDK build)
//
// Checks, and exits non-zero on any failure:
//   1. join; nothing is subscribed until asked (no auto-subscribe)
//   2. the subscription cap holds (default 8) and refuses the next one
//   3. every subscribed source is received at 1920x1080 (fake) / reports its real size (zoom)
//   4. record -> stop produces <prefix>-<stamp>/ISO-NN-<name>.mp4 + manifest.json
//   5. ffprobe: each ISO has h264 1920x1080 video AND aac 48 kHz stereo audio,
//      both tracks end together, all ISOs end together
//   6. no ISO arrival was lost; frame count matches the source rate
//   7. (fake) the synthetic clap lines up: A/V inside each ISO, and across ISOs

import { rehearsalProfile, matchesRehearsal } from './lib/rehearsal-profile.mjs';
import { monitor } from './lib/recording-resources.mjs';
import { createHash } from 'node:crypto';
import { startReceivers } from './lib/relay-rehearsal.mjs';
import { roomMoveTime, audioSlates, videoSlates, compareSlates, flashPictures } from './lib/slate-analysis.mjs';
import { checkRecovery } from './lib/check-recovery.mjs';
import { spawn } from 'node:child_process';
import { setTimeout as delay } from 'node:timers/promises';
import { Control, DiagnosticTail, runTool, scanReleasedTake } from './lib/validator-control.mjs';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmdirSync, statSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, '..');
const args = Object.fromEntries(
  process.argv.slice(2).reduce((pairs, value, i, all) => {
    if (value.startsWith('--')) pairs.push([value.slice(2), all[i + 1] && !all[i + 1].startsWith('--') ? all[i + 1] : 'true']);
    return pairs;
  }, []),
);
const bin = resolve(args.bin ?? join(root, 'build', 'bin'));
const engine = args.engine ?? 'fake';
const fake = engine === 'fake';
const wantSources = Number(args.sources ?? (fake ? 4 : 0));
const seconds = Number(args.seconds ?? 20);
const fps = Number(args.fps ?? 30);
const baseDir = resolve(args.out ?? join(root, 'build', 'validate-out'));
const meeting = args.meeting ?? (fake ? 'https://zoom.us/j/1234567890?pwd=fake' : '');
const silent = Number(args.silent ?? 0);
const roomMove = fake && args['room-move'] === 'true';  // fake: a breakout move mid-take and back
const failManifest = fake && args['fail-manifest'] === 'true';
const crashNode = fake && args['crash-node'] === 'true';
if ((args['crash-node'] || args['fail-manifest']) && (!fake || (crashNode && failManifest)))
  throw new Error('Select one fault per fake-engine run only.');
if (crashNode && !(seconds >= 10)) throw new Error('Use at least 10 seconds for the crash test.');
const rehearsal = args.rehearsal === 'true';
const priorRun = args['require-rehearsal'];
if (priorRun && !rehearsal) throw Error('A profile comparison requires a new --rehearsal run.');
const cycleCount = args.cycles === 'true' ? 10 : Number(args.cycles ?? 0);
if (args.cycles && (!Number.isInteger(cycleCount) || cycleCount < 10 || cycleCount > 100))
  throw new Error('Choose 10 to 100 cycles.');
const cycleTest = cycleCount > 0;
const heapLab = args['heap-lab'] === 'true';
if (heapLab && (!fake || !cycleTest || rehearsal))
  throw new Error('Heap diagnostics require synthetic cycles in the isolated lab.');
if (cycleTest && (!fake || failManifest || crashNode || roomMove || args.feeds || args['recover-test']))
  throw new Error('Run the ten-cycle check separately on the fake engine without faults or relay tests.');
const software = args.software === 'true';
const minutes = Number(args.minutes ?? 0);
const bitrate = Number(args.bitrate ?? 18);
if ((rehearsal || software || args.bitrate) && (!fake || !Number.isInteger(bitrate) || bitrate < 4 || bitrate > 50))
  throw new Error('Use the fake engine and an integer bitrate from 4 to 50 Mbps.');
if (fake && (!Number.isInteger(wantSources) || wantSources < 1 || wantSources > 8 ||
    !Number.isInteger(silent) || silent < 0 || silent > wantSources))
  throw new Error('Choose one to eight sources and a valid number of silent participants.');
if (rehearsal && (minutes * 60 < seconds || args.names || seconds < 60 || !Number.isSafeInteger(minutes) || minutes < 1 ||
    (args.feeds && args.concurrent !== 'true') || roomMove || crashNode || failManifest))
  throw new Error('Rehearsal requires --minutes N, --seconds 60 or longer, generated media and concurrent receivers for feeds.');
const planTest = rehearsal || (fake && args['plan-test'] === 'true');
const recoverTest = args['recover-test'] === 'true';
if (recoverTest && !fake) throw new Error('Use recovery drills with synthetic inputs only.');
const roomStayMs = 4000;
if (args['room-move-at-ms'] && (!fake || !roomMove)) throw Error('Use --room-move-at-ms only with synthetic room moves');
const roomMoveAtMs = roomMove ? roomMoveTime(seconds, args['room-move-at-ms']) : undefined;
const feeds = args.feeds ? String(args.feeds) : '';  // ndi | srt: live feeds to Pro, verified by a receiver
const concurrent = args.concurrent === 'true';
const srtSoftware = args['srt-software'] === 'true';
if (srtSoftware && (!fake || !concurrent || feeds !== 'srt'))
  throw new Error('Use --srt-software only with synthetic --feeds srt --concurrent.');
const cycle = args['receiver-cycle'] === 'true';
if (cycle && (!concurrent || seconds < 30)) throw new Error('Receiver cycling requires --concurrent and at least 30 seconds.');
if (concurrent && (!fake || !feeds || roomMove || failManifest || crashNode))
  throw new Error('Choose one synthetic concurrent relay without other faults.');
const format = args.format ? String(args.format) : '';  // e.g. 720 or 720/30 or 1080/60
const formatHeight = format ? Number(format.split('/')[0]) : 1080;
const formatFps = format && format.includes('/') ? Number(format.split('/')[1]) : 0;  // fake: the first N roster guests never send audio
const names = args.names ? args.names.split(',').map((s) => s.trim()).filter(Boolean) : [];

let silentIds = new Set();
let sawMovingRooms = false;
let stateLeaked = false;
const srtSecret = 'edge-validator-secret';
const failures = [];
const checks = [];
const startedUtc = new Date().toISOString();
const listenersInUse = new Set();
const mediaTimeout = Math.max(60_000, Math.ceil(seconds * 2000));
const check = (ok, what) => {
  what = what.replaceAll(srtSecret, '[redacted]').replaceAll(outDir, '<run>');
  console.log(`${ok ? 'PASS' : 'FAIL'}  ${what}`);
  checks.push({ ok: Boolean(ok), ...(fake ? { check: what } : {}) });
  if (!ok) failures.push(what);
  return ok;
};


if (!fake && !meeting) {
  console.error('--engine zoom needs --meeting "<full join link>"');
  process.exit(2);
}
if (!['fake', 'zoom'].includes(engine) || !Number.isFinite(seconds) || seconds <= 0 || seconds > 86400 ||
    !Number.isInteger(fps) || fps < 1 || fps > 120 || !['', 'ndi', 'srt'].includes(feeds))
  throw new Error('Invalid engine, duration, fps or feed mode');
mkdirSync(baseDir, { recursive: true });
const outDir = mkdtempSync(join(baseDir, 'run-'));
console.log('Validation run:', outDir);
const tools = {};
let resources, journalTiming, storage, sampler, encoders, cycles, slateEvidence, testedProfile;
function saveReport() {
  writeFileSync(join(outDir, 'results.json'), JSON.stringify({
    schemaVersion: 1, startedUtc, endedUtc: new Date().toISOString(), engine,
    profile: { wantSources, seconds, fps, silent, roomMove, roomMoveAtMs, crashNode, failManifest, feeds, concurrent, srtSoftware, cycle, formatHeight, formatFps },
    rehearsal, rehearsalProfile:testedProfile, software, bitrate, minutes, storage, encoders, resources, journalTiming, cycles, slateEvidence,
    tools, checks, passed: failures.length === 0,
  }, null, 2) + '\n');
}
const exe = join(bin, heapLab ? 'corevideo-edge-stall-lab.exe' : 'corevideo-edge.exe');
try {
  if (!existsSync(exe)) throw new Error('Missing node executable. Build first.');
  for (const name of ['ffprobe', 'ffmpeg']) {
    tools[name] = runTool(name, ['-version'], { encoding: 'utf8', timeout: 10000 }).stdout.split(/\r?\n/)[0];
  }
  if (rehearsal || cycleTest) {
    tools.commit = runTool('git', ['-C', root, 'rev-parse', 'HEAD'], {encoding:'utf8'}).stdout.trim();
    tools.dirty = Boolean(runTool('git', ['-C', root, 'status', '--porcelain'], {encoding:'utf8'}).stdout.trim());
    const binaries = [exe, join(bin,heapLab ? 'corevideo-edge-iso-lab.exe' : 'corevideo-edge-iso.exe'), join(bin,'corevideo-zoom-engine-fake.exe')];
    if (feeds === 'ndi') binaries.push(join(bin,'corevideo-edge-ndi-probe.exe'));
    tools.build = Object.fromEntries(binaries
      .map(file => [file.slice(bin.length + 1),createHash('sha256').update(readFileSync(file)).digest('hex')]));
  }
  tools.node = process.version;
  tools.edge = runTool(exe, ['--version'], { encoding: 'utf8', timeout: 10000 }).stdout.trim();
} catch (error) {
  check(false, error.message);
  saveReport();
  process.exit(2);
}
async function scanAfterRestart(expected, count = 2) {
  if (!fake) return;
  for (let pass = 1; pass <= count; ++pass) {
    const probe = spawn(exe, ['--fake', '--config', configPath], {
      env, windowsHide: true, stdio: ['pipe', 'pipe', 'ignore'],
    });
    const closed = new Promise(resolve => probe.once('close', resolve));
    const client = new Control(probe, () => {}, 15000);
    try {
      const reply = expected === 'locked' ? await client.send('list-recovery', { root: outDir })
        : await scanReleasedTake(client, outDir);
      const items = reply.recovery?.takes;
      if (expected === 'locked') {
        check(reply.ok && items?.length === 0 && reply.recovery.skippedLocked === 1,
          'a second node skips the active take');
      } else {
        check(reply.ok && items?.length === 1 && items[0].status === expected &&
          items[0].takeId === state.recording.takeId && items[0].files.length === state.recording.streams.length &&
          !items[0].warning && !reply.recovery.rejected && !reply.recovery.skippedLocked && !reply.recovery.truncated, 'restart ' + pass + ' discovers the take once as ' + expected);
      }
      await client.send('quit');
      probe.stdin.end();
      const timer = setTimeout(() => probe.kill(), 5000);
      try { check(await closed === 0, 'recovery scan process exited'); } finally { clearTimeout(timer); }
    } finally {
      if (probe.exitCode === null && probe.signalCode === null) probe.kill();
    }
  }
}

function checkJournal(dir, manifest, expected) {
  if (!fake) return;
  const id = manifest.takeId;
  if (!check(/^\{[A-Fa-f0-9-]{36}\}$/.test(id), 'manifest has a take ID')) return;
  const index = join(env.LOCALAPPDATA, 'CoreVideoEdge', 'pending', id + '.json');
  check(existsSync(index) === (expected !== 'closed'), 'pending registration matches the terminal state');
  if (expected !== 'closed') {
    const entry = JSON.parse(readFileSync(index, 'utf8'));
    check(entry.schemaVersion === 1 && entry.takeId === id && entry.directory === dir, 'registration locates this take');
  }
  const body = readFileSync(join(dir, 'take.events.jsonl'), 'utf8');
  const rows = body.trimEnd().split('\n').map(line => JSON.parse(line));
  check(rows.every((e, i) => e.takeId === id && e.seq === i + 1 && e.schemaVersion === 1 &&
    e.elapsedMs >= (rows[i - 1]?.elapsedMs ?? 0)), 'journal sequence, version and elapsed times');
  if (recoverTest && !roomMove) {
    const marks = rows.filter(e => e.type === 'marker');
    check(marks.length === 1 && marks[0].payload.label === 'Slate 1' && Number.isFinite(Date.parse(marks[0].payload.utc)),
      'journal records the requested marker with UTC');
  }
  if (roomMove && expected === 'closed') {
    for (const initial of rows[0].payload.slots) {
      const events = rows.filter(e => e.slot === initial.slot);
      const opened = events.find(e => e.type === 'gap-start' && e.payload.reason === 'room-change');
      const closed = events.find(e => e.type === 'gap-end' && e.payload.reason === 'room-change');
      const bindings = events.filter(e => e.type === 'binding');
      check(closed?.elapsedMs - opened?.elapsedMs >= roomStayMs && bindings.length === 1 &&
        bindings[0].seq > closed.seq && bindings[0].payload.bindingGeneration > initial.bindingGeneration,
        'S' + initial.slot + ' journal preserves the full gap and one confirmed generation');
    }
  }
  check(rows[0].type === 'registered' && rows[1].type === 'started' &&
    rows[0].payload.slots.every((s, i) => s.file === manifest.isos[i].file && !/[\\/:]/.test(s.file)),
    'slot inventory precedes start and contains relative names');
  check(!/persistent_?id|meetingId|zoom\.us|pwd=|passcode|token|sdkSecret/i.test(body), 'journal excludes meeting secrets and persistent IDs');
  if (seconds >= 4) check(rows.some(e => e.type === 'checkpoint' && e.payload.streams.length === manifest.isos.length),
    'journal has per-slot checkpoints');
  check(rows.at(-1).type === expected || (expected === 'interrupted' && !rows.some(e => ['closed', 'incomplete'].includes(e.type))),
    'journal preserves the terminal outcome or interruption');
  if (expected === 'closed') {
    const terminal = rows.at(-1).payload;
    const {priorWorstCommitMs:commitMs, priorWorstFlushMs:flushMs, priorWorstQueueMs:queueMs,
      priorSlowestCommitSeq:seq} = terminal;
    journalTiming = {commitMs, flushMs, queueMs, seq, elapsedMs:rows[seq - 1]?.elapsedMs};
    check([commitMs,flushMs,queueMs,seq].every(Number.isSafeInteger) && seq >= 2 && seq < rows.length &&
      commitMs <= 2000 && Math.max(flushMs,queueMs) <= commitMs && Math.min(flushMs,queueMs) >= 0 &&
      commitMs === manifest.outcome?.priorWorstCommitMs && flushMs === manifest.outcome?.priorWorstFlushMs &&
      queueMs === manifest.outcome?.priorWorstQueueMs && !manifest.outcome?.journalWarning,
      'journal before close: worst update ' + commitMs + ' ms, queue ' + queueMs + ' ms, write ' + flushMs + ' ms');
  }
  check(manifest.outcome?.schemaVersion === 1 && manifest.outcome.verification === 'unverified',
    'manifest does not infer verification from file closure');
}

const configPath = join(outDir, 'validate-edge.json');
writeFileSync(configPath, JSON.stringify({ displayName: 'CoreVideo Edge (validator)', filePrefix: 'validate', hardwareEncode: !software, videoBitrateMbps: bitrate }, null, 2));

const env = { ...process.env };
if (fake) {
  // Give each synthetic node a private preview root, even across node versions.
  env.LOCALAPPDATA = join(outDir, 'profile');
  env.COREVIDEO_FAKE_ENGINE_PARTICIPANTS = '9';
  env.COREVIDEO_FAKE_NO_CHURN = '1';
  env.COREVIDEO_FAKE_CLAP_MS = '2000';
  env.COREVIDEO_FAKE_FLASH_FRAMES = String(flashPictures(fps, formatFps));
  env.COREVIDEO_FAKE_ENGINE_FPS = String(fps);
  env.COREVIDEO_FAKE_SILENT_PARTICIPANTS = String(silent);
  if (roomMove) {
    env.COREVIDEO_FAKE_ENGINE_LOG = join(outDir, 'fixture.log');
    env.COREVIDEO_FAKE_ROOM_MOVE_AT_MS = String(roomMoveAtMs);
    env.COREVIDEO_FAKE_ROOM_MOVE_MS = String(roomStayMs);
  }
}
const child = spawn(exe, [fake ? '--fake' : '--engine', ...(fake ? [] : [join(bin, 'corevideo-zoom-engine.exe')]), '--config', configPath], {
  env,
  stdio: ['pipe', 'pipe', 'pipe'],
});
const diagnostics = new DiagnosticTail(srtSecret);
child.stderr.setEncoding('utf8');
child.stderr.on('data', chunk => diagnostics.append(chunk));
let state = null;
const control = new Control(child, (message, line) => {
  stateLeaked ||= line.includes(srtSecret);
  state = message;
  if (message.movingRooms) sawMovingRooms = true;
});
const send = (cmd, fields) => control.send(cmd, fields);
const sleep = ms => control.sleep(ms);

async function waitFor(predicate, timeoutMs, what) {
  const deadline = performance.now() + timeoutMs;
  while (performance.now() < deadline) {
    if (state && predicate(state)) return true;
    await sleep(100);
  }
  check(false, `${what} (timed out after ${timeoutMs / 1000}s; phase=${state?.phase} error=${state?.error ?? ''})`);
  return false;
}

function ffprobe(file) {
  const r = runTool('ffprobe', ['-v', 'error', '-show_streams', '-show_format', '-of', 'json', file], { encoding: 'utf8' });

  return JSON.parse(r.stdout);
}

async function main() {
  console.log(`corevideo-edge: ${exe} (${fake ? 'fake engine' : 'Zoom engine'})`);
  await waitFor((s) => s.phase === 'idle', 10000, 'node starts idle');

  const joined = await send('join', { meeting });
  check(joined.ok, `join accepted${joined.ok ? '' : ': ' + joined.error}`);
  if (!(await waitFor((s) => s.phase === 'in-meeting' && Array.isArray(s.participants) && s.participants.length > 0,
    fake ? 30000 : 120000, 'joined the meeting and received the roster'))) return;

  await sleep(2000);
  const others = state.participants.filter((p) => !p.self);
  silentIds = new Set(state.participants.slice(0, silent).map((p) => p.id));
  check(state.participants.every((p) => p.slot === undefined && p.received === undefined),
    `nothing subscribed or received before the operator asked (${others.length} others in the meeting)`);
  const self = state.participants.find((p) => p.self);
  if (self) check(self.muted && !self.videoOn, `this node is in the meeting muted with its camera off (${self.name})`);
  else console.log(`INFO  roster has no self row (${fake ? 'the fake engine omits it' : 'unexpected'})`);

  let picks;
  if (names.length) picks = names.map((n) => others.find((p) => p.name.toLowerCase() === n.toLowerCase())).filter(Boolean);
  else picks = others.filter((p) => p.videoOn).slice(0, wantSources);
  check(picks.length > 0 && (names.length === 0 || picks.length === names.length), `found ${picks.length} participant(s) to subscribe`);

  if (rehearsal && !check(picks.length === wantSources, 'all requested synthetic participants found')) return;

  // Cap: subscribe everyone available up to cap+1, expect exactly cap accepted.
  const cap = state.maxSubscriptions;
  const candidates = [...picks, ...others.filter((p) => !picks.includes(p))];
  const accepted = [];
  let refusal = null;
  for (const p of candidates.slice(0, cap + 1)) {
    const r = await send('subscribe', { participantId: p.id, on: true });
    if (r.ok) accepted.push(p);
    else refusal = r.error;
  }
  if (candidates.length > cap) {
    check(accepted.length === cap && refusal, `cap of ${cap} enforced (${accepted.length} accepted; refused: "${refusal}")`);
  } else {
    console.log(`INFO  only ${candidates.length} candidates; cap refusal not exercised`);
  }
  const extraSlots = state.participants.filter((x) => accepted.some((a) => a.id === x.id) && !picks.includes(accepted.find((a) => a.id === x.id))).map((x) => x.slot);
  for (const p of accepted.filter((a) => !picks.includes(a))) {
    const r = await send('subscribe', { participantId: p.id, on: false });
    check(r.ok, `unsubscribed extra ${p.name}`);
  }
  if (extraSlots.length && state.previewDir) {
    await sleep(800);
    check(extraSlots.every((slot) => !existsSync(join(state.previewDir, `slot-${slot}.cvp`))), `unrouted slot preview files removed (${extraSlots.join(', ')})`);
  }

  const pickIds = new Set(picks.map((p) => p.id));
  await waitFor((s) => s.participants?.filter((p) => pickIds.has(p.id)).every((p) => p.received?.receiving), 20000,
    'every subscribed source is being received');
  for (const p of state.participants.filter((x) => pickIds.has(x.id))) {
    const r = p.received;
    if (fake) check(r && r.width === 1920 && r.height === 1080, `${p.name} received at ${r?.width}x${r?.height} (1080p requested)`);
    else console.log(`INFO  ${p.name} received at ${r?.width}x${r?.height}`);
  }
  check(state.participants.filter((p) => !pickIds.has(p.id)).every((p) => !p.received),
    'no unsubscribed participant is being received');

  // Monitor previews: one memory-mapped file per routed slot (PROTOCOL.md).
  await sleep(1500);
  check(typeof state.previewDir === 'string' && existsSync(state.previewDir), `preview folder published (${state.previewDir})`);
  for (const p of state.participants.filter((x) => pickIds.has(x.id))) {
    const file = join(state.previewDir ?? '', `slot-${p.slot}.cvp`);
    if (!check(existsSync(file), `${p.name}: preview file slot-${p.slot}.cvp exists`)) continue;
    const b = readFileSync(file);
    const magic = b.toString('latin1', 0, 4);
    const [w, h, frames] = [b.readUInt32LE(12), b.readUInt32LE(16), b.readUInt32LE(32)];
    const fpsX100 = b.readInt32LE(36);
    const db = b.readInt32LE(40);
    const heartbeat = Number(b.readBigInt64LE(48)), lastFrame = Number(b.readBigInt64LE(56));
    let lit = 0;
    for (let i = 64 + 2; i < b.length; i += 4 * 97) if (b[i] > 16) lit++;
    // Live Zoom delivers in bursts while it ramps up after a subscribe.
    check(magic === 'CVEP' && w === 480 && h === 270 && frames > 0 && heartbeat - lastFrame < (fake ? 1000 : 3000) && lit > 0,
      `${p.name}: preview live (${frames} frames, last ${heartbeat - lastFrame} ms ago, ${lit} lit samples)`);
    if (fake) {
      check(fpsX100 >= (fps - 6) * 100 && fpsX100 <= (fps + 3) * 100 && Math.abs((p.received?.fps ?? 0) - fpsX100 / 100) < 6,
        `${p.name}: measured ${fpsX100 / 100} fps in the preview, ${p.received?.fps} in state (source ${fps})`);
      if (!silentIds.has(p.id)) check(db > -6000 && db <= 0 && typeof p.received?.audioDb === 'number',
        `${p.name}: audio level measured (${db / 100} dBFS)`);
    }
  }

  // Engine On: Off stops every feed (the engine forgets its subscriptions);
  // On brings them all back without the operator re-routing anything.
  if (fake && !roomMove) {
    const off = await send('engine', { on: false });
    check(off.ok && (await waitFor((s) => s.rawMedia?.active === false && s.engineOn === false, 10000, 'raw media off')),
      'Engine Off: raw media released');
    const refused = await send('record-start');
    check(!refused.ok && /raw media/i.test(refused.error), 'Engine Off: recording refused before opening files');
    await sleep(3500);
    check(state.participants.filter((p) => pickIds.has(p.id)).every((p) => !p.received?.receiving),
      'Engine Off: no routed source is being received');
    const on = await send('engine', { on: true });
    check(on.ok && (await waitFor((s) => s.rawMedia?.active === true &&
      s.participants?.filter((p) => pickIds.has(p.id)).every((p) => p.received?.receiving), 15000, 'feeds back')),
      'Engine On: every routed source is received again with no re-routing');
  }
  if (format) {
    const f = await send('set-record-format', { height: formatHeight });
    check(f.ok, `record format ${formatHeight}p${f.ok ? '' : ': ' + f.error}`);
    // The frame rate is per routed slot (set-fps), not part of the format.
    const slots = state.subscriptions.map((s) => s.slot);
    const rates = await Promise.all(slots.map((slot) => send('set-fps', { slot, fps: formatFps })));
    check(rates.every((r) => r.ok), `every slot set to ${formatFps ? formatFps + ' fps constant' : 'as delivered'}`);
  }
  if (feeds && !concurrent) await checkFeeds(pickIds);
  const setup = () => concurrent ? startReceivers({mode: feeds, state: () => state, send,
    check, waitFor, sleep, listeners: listenersInUse, seconds, fps, cycle, srtSoftware, isoHardware: !software, bin, outDir, secret: srtSecret,
    ffprobe, leaked: () => stateLeaked || diagnostics.leaked}) : null;
  const folder = await send('set-record-folder', { path: outDir });
  check(folder.ok, `record folder set to ${outDir}`);
  let plan;
  if (rehearsal || cycleTest) sampler = monitor({node:child, outDir, here, check, state:() => state});
  if (rehearsal) {
    const probe = await send('record-preflight', {mode:'rehearsal', plannedMinutes:minutes, reserveBytes:3 * 2 ** 30});
    storage = probe.preflight;
    if (!check(probe.ok && storage?.mode === 'rehearsal' && storage.elapsedMs >= 30000 && !storage.missedDeadlines &&
        storage.bytesWritten * 800 >= storage.bytesPerSecond * storage.elapsedMs && storage.encoderVerified === false &&
        !readdirSync(outDir).some(n => n.startsWith('.edge-probe-')),
        'sustained write ' + storage?.bytesWritten + ' bytes in ' + storage?.elapsedMs + ' ms, worst flush ' +
        storage?.worstWriteUs + ' us, missed deadlines ' + storage?.missedDeadlines + (probe.error ?? ''))) return;
  }
  if (rehearsal) {
    testedProfile = rehearsalProfile({tools, destination:baseDir, sample:sampler.last(), slots:state.subscriptions,
      settings:{sources:wantSources, fps, silent, formatHeight, formatFps, software, bitrate, feeds, srtSoftware,
        receiverCycle:cycle, minutes, reserveBytes:3 * 2 ** 30}});
    if (priorRun) {
      let matched = false;
      try {
        if (!tools.dirty && statSync(priorRun).size <= 16 * 1024 * 1024)
          matched = matchesRehearsal(JSON.parse(readFileSync(priorRun, 'utf8')), testedProfile);
      } catch { /* never print input contents or path */ }
      if (!check(matched, 'prior successful rehearsal matches this clean build, drive, driver and planned load')) return;
    }
  }
  const receivers = await setup();
  if (planTest) {
    const fields = {plannedMinutes:rehearsal ? minutes : Math.floor(seconds / 60) + 2, reserveBytes:3 * 2 ** 30};
    if (!rehearsal) {
      check(!(await send('record-preflight', {plannedMinutes:2.5})).ok, 'fractional plan refused');
      const oversized = {plannedMinutes:100000, reserveBytes:2 ** 47};
      const large = await send('record-preflight', oversized);
      check(!large.ok && !large.preflight?.fits, 'oversized plan refused at preflight');
      if (!check(!(await send('record-start', oversized)).ok, 'oversized plan independently refused at start')) return;
      const initial = await send('record-preflight', fields);
      if (!check(initial.ok && initial.preflight?.fits, 'quick storage plan fits')) return;
      await send('set-record-folder', {path:join(outDir,'profile')});
      const stale = await send('record-start', {...fields, configurationRevision:initial.preflight.configurationRevision});
      if (!check(!stale.ok && /changed/i.test(stale.error), 'changed destination invalidates preflight')) return;
      await send('set-record-folder', {path:outDir});
    }
    const checked = await send('record-preflight', fields);
    if (!check(checked.ok && checked.preflight?.reserveBytes === fields.reserveBytes &&
        checked.preflight?.bytesPerSecond === picks.length * (bitrate * 125000 + 24000), 'preflight rate and reserve match the selected inputs')) return;
    const encoderCheck = checked.preflight.checks?.find(c => c.name === 'encoder');
    check(encoderCheck?.severity === 'warning' && encoderCheck.evidence.includes(software ? 'software requested' : 'hardware requested') &&
      (!concurrent || encoderCheck.evidence.includes(feeds.toUpperCase())),
      'preflight distinguishes storage from unverified encoder and relay capacity');
    plan = {...fields, configurationRevision:checked.preflight.configurationRevision};
  }
  const start = await send('record-start', plan);
  if (!check(start.ok, `record-start${start.ok ? '' : ': ' + start.error}`)) return;
  const takeStarted = Date.now();
  if (recoverTest && !roomMove) {
    const takeId = state.recording.takeId;
    check(!(await send('mark-take', {takeId:'old',label:'Slate'})).ok &&
      !(await send('mark-take', {takeId,label:'x'.repeat(81)})).ok &&
      !(await send('mark-take', {takeId,label:'https://example.invalid'})).ok,
      'stale, oversize and link markers refused');
    const marked = await send('mark-take', {takeId,label:'Slate 1'});
    check(marked.ok && Number.isSafeInteger(marked.elapsedMs) && marked.elapsedMs >= 0,
      'node measured the marker offset');
  }
  let profileChanged = false;
  const original = state.subscriptions;
  const rosterSize = state.participants.length;
  let confirmed = false;
  async function confirmFixture() {
    if (!roomMove || confirmed || !sawMovingRooms || state.movingRooms || !state.rawMedia?.active ||
        state.participants?.length !== rosterSize || !state.recording?.active) return;
    confirmed = true;
    check(state.subscriptions.every(s => !s.present && s.confirmationRequired && s.gapMs >= roomStayMs),
      'no automatic reassignment, even with matching guest IDs and names');
    check(!(await send('comms-key', {slot: 1, on: true, leaseMs: 1000})).ok, 'talkback blocked while uncertain');
    for (const [i, old] of original.entries()) {
      const fields = {takeId: state.recording.takeId, rosterRevision: state.rosterRevision,
        slot: old.slot, candidateId: old.participantId};
      if (!i) {
        for (const invalid of [{takeId: ''}, {rosterRevision: 'old'}, {candidateId: 0}])
          check(!(await send('confirm-rebind', {...fields, ...invalid})).ok, 'invalid confirmation refused');
      } else check(!(await send('confirm-rebind', {...fields, candidateId: original[0].participantId})).ok,
        'already routed guest refused');
      const reply = await send('confirm-rebind', fields);
      if (!check(reply.ok && reply.bindingGeneration > old.bindingGeneration,
          'S' + old.slot + ' received fresh engine confirmation ' + (reply.error ?? ''))) return;
      if (!await waitFor(s => s.rosterRevision !== fields.rosterRevision &&
          s.subscriptions.some(x => x.slot === old.slot && x.present && x.bindingGeneration === reply.bindingGeneration),
          2000, 'new mapping visible')) return;
    }
  }
  for (let t = 0; t < seconds; t += 5) {
    const deadline = takeStarted + Math.min(t + 5, seconds) * 1000;
    while (Date.now() < deadline) {
      await sleep(Math.min(roomMove ? 100 : receivers ? 250 : 5000, deadline - Date.now()));
      if (receivers) await receivers.observe(seconds - (Date.now() - takeStarted) / 1000);
      await confirmFixture();
    }
    if (rehearsal && state.storagePlan?.configurationRevision !== plan.configurationRevision)
      profileChanged = true;
    const line = (state.recording?.streams ?? []).map((s) =>
      `${s.name}: ${s.videoFrames}f ${(s.audioSamples / 48000).toFixed(1)}s-audio lost=${s.videoLost} backlog<=${s.encoderBacklogPeak}${s.warning ? ' WARN ' + s.warning : ''}`).join(' | ');
    console.log(`      t=${Math.min(seconds, t + 5)}s  ${line}`);
  }
  if (roomMove) {
    check(confirmed, 'the fake operator reviewed the full returning roster');
    check(sawMovingRooms, 'the node reported a room move and stayed in the meeting (no take stop)');
    check(state.phase === 'in-meeting' && state.recording?.active, 'after the move: still in the meeting, still recording');
    check(state.participants?.filter((p) => pickIds.has(p.id)).every((p) => p.slot && p.received?.receiving),
      'after the move: every routed guest is back in their slot and received again');
  }
  if (planTest) {
    const r = state.recording;
    check(r.reserveBytes === plan.reserveBytes && r.remainingSeconds > 0, 'recording reports remaining usable time and reserve');
    if (seconds < 60) check(r.observedBytesPerSecond === undefined, 'no premature observed rate');
    if (seconds >= 67) check(r.observedBytesPerSecond > 0, 'observed aggregate growth after a full minute');
  }
  if (failManifest) await scanAfterRestart('locked', 1);
  const takeSeconds = (Date.now() - takeStarted) / 1000;
  if (crashNode) {
    // Interrupt only the synthetic node we spawned. Never touch other running instances.
    const rec = state.recording;
    if (!check(rec?.active && rec.streams.length === picks.length, 'all test streams active at interruption')) return;
    control.expectExit();
    if (!check(child.kill(), 'interrupted the fake recording node')) return;
    if (!(await waitFor(() => child.exitCode !== null || child.signalCode !== null, 10000, 'node exited'))) return;
    const manifest = JSON.parse(readFileSync(join(rec.sessionDir, 'manifest.json'), 'utf8'));
    checkJournal(rec.sessionDir, manifest, 'interrupted');
    await scanAfterRestart('incomplete');
    if (recoverTest) await checkRecovery(exe, env, rec.sessionDir, manifest.takeId, check);
    check(manifest.complete === false, 'interrupted take remains marked incomplete');
    for (const stream of rec.streams) {
      const probe = ffprobe(stream.path);
      const durations = ['video', 'audio'].map(type => Number(probe?.streams.find(s => s.codec_type === type)?.duration));
      const recovered = Math.min(...durations);
      check(recovered >= takeSeconds - 3, `${stream.name}: recovered ${recovered.toFixed(2)} s of both tracks after ${takeSeconds.toFixed(2)} s`);
      const decode = runTool('ffmpeg', ['-v', 'error', '-xerror', '-i', stream.path, '-map', '0:v:0', '-map', '0:a:0', '-f', 'null', '-'], { timeout: mediaTimeout });
      check(decode.status === 0, `${stream.name}: interrupted file decodes without errors`);
    }
    return;
  }
  // Simulate an unwritable final manifest without filling the recording volume.
  // Only touch the fake take's temporary path and remove our empty directory.
  let stop;
  if (failManifest) {
    const temp = join(state.recording.sessionDir, 'manifest.json.tmp');
    mkdirSync(temp);
    try { stop = await send('record-stop'); } finally { rmdirSync(temp); }
    check(!stop.ok && /manifest\.json/.test(stop.error), 'record-stop reports the failed manifest write');
  } else {
    stop = await send('record-stop');
    check(stop.ok, `record-stop${stop.ok ? '' : ': ' + stop.error}`);
  }
  await waitFor((s) => s.recording && !s.recording.active && s.recording.streams.length === picks.length &&
    s.recording.streams.every((x) => x.state === 'finalized' || x.state === 'failed'), 30000, 'every ISO finalized');

  const rec = state.recording;
  if (rehearsal) {
    resources = sampler.report(takeStarted, takeStarted + seconds * 1000, picks.length);
    check(!profileChanged && state.storagePlan?.configurationRevision === plan.configurationRevision,
      'recording profile remained unchanged through stop');
  }
  if (receivers) await receivers.finish();
  const health = rec.streams;
  encoders = health.map(({slot, encoder, worstMs, cadenceRepeats, cadenceSkipped, videoFrames,
      videoLost, videoDropped, audioLostPackets, encoderBacklogPeak}) => ({slot, encoder, worstMs,
        cadenceRepeats, cadenceSkipped, videoFrames, videoLost, videoDropped, audioLostPackets, encoderBacklogPeak}));
  if (rehearsal || software) check(encoders.every(e => e.encoder === (software ? 'software' : 'hardware')),
    'all encoders match requested path, measured ' + encoders.map(e => e.encoder).join(', '));
  for (const s of health) {
    check(s.state === 'finalized' && !s.warning, `${s.name}: finalized (${s.encoder ?? 'encoder unknown'} encoder)${s.warning ? ' - ' + s.warning : ''}`);
    check(s.videoLost === 0, `${s.name}: no ISO arrival lost (lost=${s.videoLost})`);
    check(s.audioLostPackets === 0, `${s.name}: no audio packets lost (lost=${s.audioLostPackets})`);
    // Live 2026-11-09: an unbounded encoder backlog took the machine to 50 GB.
    check(s.videoDropped === 0 && s.encoderBacklogPeak <= 30,
      `${s.name}: encoder kept up (backlog peak ${s.encoderBacklogPeak} samples, ${s.videoDropped} dropped)`);
    if (fake) {
      const effFps = formatFps || fps;
      const expected = effFps * takeSeconds - (roomMove ? fps * (roomStayMs / 1000 + 1.5) : 0);
      const total = s.videoFrames + (formatFps ? s.cadenceRepeats : 0);
      check(roomMove ? s.videoFrames >= fps * (takeSeconds - roomStayMs / 1000 - 3) * 0.5 : total >= expected * 0.9 && total <= expected * 1.05,
        `${s.name}: ${s.videoFrames} frames for ${takeSeconds.toFixed(1)} s at ${fps} fps (expected ~${Math.round(expected)})`);
      if (silentIds.has(s.participantId))
        check(s.audioSamples === 0, `${s.name}: silent guest, no isolated audio (track is silence)`);
      else
        check(s.audioSamples > 0.9 * 48000 * (takeSeconds - (roomMove ? roomStayMs / 1000 + 2 : 0)),
          `${s.name}: ${(s.audioSamples / 48000).toFixed(2)} s of isolated audio${roomMove ? ' (absent during the move is silence)' : ''}`);
    }
  }

  if (cycleTest) {
    cycles = [];
    const ids = new Set([rec.takeId]);
    async function sampleIdle() {
      const after = Date.now() + 500;
      if (!await waitFor(() => sampler.last()?.utc >= after, 12000, 'idle process sample')) return false;
      const sample = sampler.last();
      const node = sample.processes.find(p => p.pid === child.pid);
      if (!check(node && !sample.processes.some(p => /^corevideo-edge-iso(-lab)?$/.test(p.role)),
          'all ISO helpers exited after cycle ' + (cycles.length + 1))) return false;
      if (heapLab && !check(state.labHeap?.allocated > 0 && state.labHeap.committed >= state.labHeap.allocated,
          'idle default heap counters available')) return false;
      cycles.push({privateBytes:node.privateBytes, handles:node.handles, threads:node.threads,
        ...(heapLab ? {labHeap:state.labHeap} : {})});
      return true;
    }
    if (!await sampleIdle()) return;
    for (let i = 2; i <= cycleCount; ++i) {
      if (!check((await send('record-start', plan)).ok, 'cycle ' + i + ' begins') ||
          !await waitFor(s => s.recording.active && !ids.has(s.recording.takeId), 5000, 'unique active take')) return;
      const takeId = state.recording.takeId;
      ids.add(takeId);
      await sleep(5100);
      if (!check((await send('record-stop', {expectedTakeId:takeId})).ok, 'cycle ' + i + ' ends') ||
          !await waitFor(s => !s.recording.busy && !s.recording.active, 5000, 'take released')) return;
      const ended = state.recording;
      if (!check(ended.takeId === takeId && ended.streams.length === picks.length &&
          ended.streams.every(s => s.state === 'finalized' && !s.warning && !s.audioLostPackets &&
            !s.videoLost && !s.videoDropped && s.encoderBacklogPeak <= 30), 'cycle ' + i + ' media counters')) return;
      for (const stream of ended.streams) runTool('ffmpeg',
        ['-nostdin','-v','error','-xerror','-i',stream.path,'-map','0:v:0','-map','0:a:0','-f','null','-'],
        {timeout:60000});
      if (!await sampleIdle()) return;
    }
    for (const key of ['privateBytes','handles']) {
      const values = cycles.map(c => c[key]);
      check(values.at(-1) <= values[0] * 1.1, 'idle node ' + key + ' across ' + cycleCount + ' cycles ' + values.join(', '));
    }
  }
  await send('leave');
  await waitFor((s) => s.phase === 'idle', 15000, 'left the meeting');
  await send('quit');

  // ---- files ----
  const dir = rec.sessionDir;
  check(dir && existsSync(dir), `session folder ${dir}`);
  const files = readdirSync(dir).sort();
  const isoFiles = files.filter((f) => /^ISO-\d\d-.+\.mp4$/.test(f));
  check(isoFiles.length === picks.length, `${isoFiles.length} ISO file(s): ${isoFiles.join(', ')}`);
  check(!files.includes('Program.mp4'), 'no Program.mp4 (Edge has no program)');
  if (fake) check(dir.startsWith(join(outDir, 'validate-')), 'read the configured prefix from the validation profile');
  check(files.includes('manifest.json'), 'manifest.json present');
  const manifest = JSON.parse(readFileSync(join(dir, 'manifest.json'), 'utf8'));
  checkJournal(dir, manifest, failManifest ? 'incomplete' : 'closed');
  if (failManifest) await scanAfterRestart('incomplete');
  if (recoverTest) await checkRecovery(exe, env, dir, manifest.takeId, check);
  if (planTest && !failManifest && takeSeconds + 1 < plan.plannedMinutes * 60)
    check(manifest.outcome?.intendedDurationMs === plan.plannedMinutes * 60000 && manifest.outcome.warning,
      'early operator stop reports an interruption even with finalized files');
  if (failManifest) {
    check(manifest.complete === false && /manifest\.json/.test(rec.warning), 'original incomplete manifest and operator warning preserved');
  } else {
    check(manifest.complete === true && manifest.isos.length === picks.length, `manifest complete with ${manifest.isos.length} ISO entries`);
    for (const f of isoFiles) {
      const iso = manifest.isos.find((s) => s.file === f);
      check(iso?.state === 'finalized' && iso.bytes === statSync(join(dir, f)).size && !iso.warning,
        `${f}: manifest confirms finalization, actual file size and no warnings`);
    }
  }

  const durations = [];
  for (const f of isoFiles) {
    const path = join(dir, f);
    const probe = ffprobe(path);
    if (!check(probe, `${f}: ffprobe reads it`)) continue;
    const v = probe.streams.find((s) => s.codec_type === 'video');
    const a = probe.streams.find((s) => s.codec_type === 'audio');
    const wantW = Math.round(formatHeight * 16 / 9);
    check(v && v.codec_name === 'h264' && v.width === wantW && v.height === formatHeight, `${f}: video ${v?.codec_name} ${v?.width}x${v?.height}`);
    if (formatFps) check(v && v.avg_frame_rate === `${formatFps}/1`, `${f}: constant ${v?.avg_frame_rate} fps`);
    check(a && a.codec_name === 'aac' && Number(a.sample_rate) === 48000 && a.channels === 2,
      `${f}: audio ${a?.codec_name} ${a?.sample_rate} Hz x${a?.channels}`);
    const vd = Number(v?.duration), ad = Number(a?.duration), fd = Number(probe.format.duration);
    check(Math.abs(vd - ad) < 0.1, `${f}: video ${vd.toFixed(3)} s and audio ${ad.toFixed(3)} s end together`);
    check(Math.abs(fd - takeSeconds) < 1.5, `${f}: ${fd.toFixed(2)} s long for a ${takeSeconds.toFixed(1)} s take`);
    durations.push(fd);
  }
  if (durations.length > 1) {
    const spread = Math.max(...durations) - Math.min(...durations);
    check(spread < 0.2, `all ISOs end together (spread ${(spread * 1000).toFixed(0)} ms)`);
  }

  if (fake) {
    const tracks = [];
    for (const f of isoFiles) {
      const path = join(dir, f);
      const iso = health.find((s) => s.path && s.path.endsWith(f));
      const id = original.find(x => x.slot === iso?.slot)?.participantId;
      if (!check(id && id === iso.participantId, f + ': guest matches the initial assignment')) continue;
      const video = await videoSlates(path, id, mediaTimeout);
      const audio = await audioSlates(path, id, mediaTimeout);
      const silent = silentIds.has(id);
      check(video.matched > 0 && !video.wrong, f + ': ' + video.matched + ' color matches, ' + video.wrong +
        ' foreign frames' + (video.wrong ? ' from ' + video.firstWrong + 's' : ''));
      check(!audio.wrong && (silent ? audio.matched === 0 : audio.matched > 0),
        f + ': ' + audio.matched + ' packets at ' + audio.frequency + ' Hz, ' + audio.wrong +
        ' foreign tones' + (audio.wrong ? ' from ' + audio.firstWrong + 's' : ''));
      tracks.push({f, silent, video: video.times, audio: audio.times});
    }
    const gaps = [];
    if (roomMove) {
      const events = readFileSync(join(dir, 'take.events.jsonl'), 'utf8').trim().split('\n').map(line => JSON.parse(line));
      for (const e of events.filter(e => e.type === 'gap-start' && e.payload.reason === 'room-change')) {
        const end = events.find(x => x.slot === e.slot && x.seq > e.seq && x.type === 'gap-end');
        if (end) gaps.push([e.elapsedMs / 1000, end.elapsedMs / 1000]);
      }
    }
    const metrics = compareSlates(tracks, takeSeconds, gaps);
    if (fake && roomMove) {
      const fixture = join(outDir, 'fixture.log');
      if (existsSync(fixture) && statSync(fixture).size <= 4 * 1024 * 1024) {
        metrics.boundaries = [...readFileSync(fixture, 'utf8').matchAll(
          /^room-slate status=(14|15) since_us=(\d+) pending=(\d+) not_started=(\d+)\r?$/gm)]
          .map(([,status, since, pending, notStarted]) => ({
            status:Number(status), sinceUs:Number(since), pending:Number(pending), notStarted:Number(notStarted),
          }));
      }
      metrics.gaps = gaps;
    }
    // No guest names, paths or raw samples in hosted artifacts. Retain all
    // timing pairs for short fixtures and representative events on long runs.
    const sample = values => values.length <= 40 ? values
      : [values[0], values[Math.floor(values.length / 2)], values.at(-1)];
    if (fake) slateEvidence = {
      ...metrics, flashPictures:flashPictures(fps, formatFps),
      tracks:tracks.map(({video, audio, silent, missing, extra, skews}, i) => ({
        index:i + 1, silent, missing, extra, videoCount:video.length, audioCount:audio.length,
        videoSeconds:sample(video), audioSeconds:sample(audio), pairedSkewMs:sample(skews),
      })),
    };
    for (const {f, silent, video, audio, skews} of tracks) {
      if (silent) {
        check(video.length >= 2 && audio.length === 0, f + ': silent guest, no audio claps');
        continue;
      }
      const worst = skews.reduce((m,x) => Math.abs(x) > Math.abs(m) ? x : m, 0);
      const drift = skews.at(-1) - skews[0];
      check(skews.length >= 2 && Math.abs(worst) <= 45, f + ': worst skew ' + worst.toFixed(1) +
        ' ms across ' + skews.length + ' pairs, first-to-last change ' + drift.toFixed(1) + ' ms');
    }
    check(metrics.count >= 2 && !metrics.missing && !metrics.extra && metrics.maxSpread <= 40,
      metrics.count + ' slates, ' + metrics.missing + ' missing, ' + metrics.extra + ' extra, worst camera spread ' +
      metrics.maxSpread.toFixed(1) + ' ms');
  }
}

// Live feeds: NDI is received by the probe (as Pro's NDI input would); SRT by
// FFmpeg listening on Pro's ports and recording (exactly Pro's role).
async function checkFeeds(pickIds) {
  const routed = state.participants.filter((p) => pickIds.has(p.id));
  if (feeds === 'ndi') {
    const r = await send('set-feeds', { mode: 'ndi' });
    if (!check(r.ok, `feeds: NDI on${r.ok ? '' : ': ' + r.error}`)) return;
    await waitFor((s) => s.feeds?.slots?.length === routed.length && s.feeds.slots.every((f) => f.state === 'sending'), 15000, 'every feed sending');
    for (const p of routed.slice(0, 2)) {
      const f = state.feeds.slots.find((x) => x.slot === p.slot);
      const probe = runTool(join(bin, 'corevideo-edge-ndi-probe.exe'), ['--name', f.target, '--seconds', '6'], { encoding: 'utf8', timeout: 60000 });
      let m = {};
      try { m = JSON.parse(probe.stdout.trim().split(/\r?\n/).pop()); } catch { m = { ok: false, error: probe.stdout + probe.stderr }; }
      check(m.ok && (!fake || (m.width === 1920 && m.height === 1080 && m.fps >= fps * 0.85)) && m.audioRate === 48000 && m.audioChannels === 2 && m.audioSeconds > 4 && m.metadata,
        `NDI ${f.target}: received ${m.width}x${m.height} at ${m.fps} fps, audio ${m.audioRate} Hz x${m.audioChannels} ${m.audioSeconds} s (peak ${m.audioPeakDb} dB), guest metadata ${m.metadata}${m.error ? ' ' + m.error : ''}`);
    }
    await sleep(500);
    const after = state.feeds.slots.find((x) => x.slot === routed[0].slot);
    check(after && typeof after.receivers === 'number', `NDI receivers measured by the sender (${after?.receivers})`);
  } else if (feeds === 'srt') {
    const listeners = routed.slice(0, 2).map((p) => {
      const port = 20000 + p.slot - 1;
      const file = join(outDir, `srt-slot-${p.slot}.ts`);
      const proc = spawn('ffmpeg', ['-hide_banner', '-loglevel', 'error', '-y', '-i', `srt://127.0.0.1:${port}?mode=listener&latency=120000&passphrase=${srtSecret}&pbkeylen=16`, '-c', 'copy', '-t', '8', file], { windowsHide: true, stdio: 'ignore', timeout: 30000 });
      listenersInUse.add(proc);
      const done = new Promise(resolveListener => {
        proc.once('error', () => resolveListener(false));
        proc.once('close', code => { listenersInUse.delete(proc); resolveListener(code === 0); });
      });
      return { p, port, file, done };
    });
    await sleep(1000);
    const r = await send('set-feeds', { mode: 'srt', srtHost: '127.0.0.1', srtBasePort: 20000, srtLatencyMs: 120, srtPassphrase: srtSecret });
    if (!check(r.ok, `feeds: SRT on${r.ok ? '' : ': ' + r.error}`)) return;
    await Promise.all(listeners.map(async l => check(await l.done, `SRT receiver on port ${l.port} finished`)));
    for (const l of listeners) {
      const probe = existsSync(l.file) ? ffprobe(l.file) : null;
      const v = probe?.streams.find((s) => s.codec_type === 'video');
      const a = probe?.streams.find((s) => s.codec_type === 'audio');
      const d = Number(probe?.format?.duration ?? 0);
      check(v?.codec_name === 'h264' && v.width === 1920 && v.height === 1080 && a?.codec_name === 'aac' && Number(a.sample_rate) === 48000 && d > 6,
        `SRT slot ${l.p.slot} -> 127.0.0.1:${l.port}: ${v?.codec_name} ${v?.width}x${v?.height} + ${a?.codec_name} ${a?.sample_rate} Hz, ${d.toFixed(1)} s`);
    }
    check(state.feeds.srtEncrypted === true && !stateLeaked && !diagnostics.leaked,
      'SRT passphrase used (encrypted) but never in any state line or the node log');
    const f = state.feeds.slots.find((x) => x.slot === routed[2]?.slot);
    if (f) check(f.state === 'failed' && /not listening/.test(f.error ?? ''), `a slot with no listener says so: "${f.error}"`);
  }
  const off = await send('set-feeds', { mode: 'off' });
  check(off.ok && (await waitFor((s) => s.feeds?.mode === 'off' && s.feeds.slots.length === 0, 10000, 'feeds off')), 'feeds: off stops every feed');
}

try {
  await main();
} catch (error) {
  check(false, `validator crashed: ${error.stack ?? error}`);
} finally {
  sampler?.stop();
  for (const proc of listenersInUse) proc.kill();
  control.expectExit();
  child.stdin.end();
  const deadline = performance.now() + (state?.recording?.active ? 65_000 : 10_000);
  while (child.exitCode === null && child.signalCode === null && child.pid && performance.now() < deadline) await delay(100);
  if (child.exitCode === null && child.signalCode === null && child.pid) {
    check(false, 'Node shutdown deadline exceeded');
    child.kill();
  }
  if (!crashNode && child.exitCode !== 0) check(false, 'Node returned a nonzero exit code');
  if (stateLeaked || diagnostics.leaked) check(false, 'SRT secret appeared in diagnostics');
  saveReport();
  writeFileSync(join(outDir, 'corevideo-edge.log'), diagnostics.text);
  console.log(`\nlog: ${join(outDir, 'corevideo-edge.log')}`);
  console.log(failures.length ? `\n${failures.length} FAILURE(S)` : '\nALL CHECKS PASSED');
  process.exit(failures.length ? 1 : 0);
}

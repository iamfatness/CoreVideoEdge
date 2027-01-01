// Disposable fake node only. A completed measurement can include a FAILED deadline.
import { spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, readFileSync, rmdirSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { Control, runTool } from './lib/validator-control.mjs';

const [point, seconds = '10'] = process.argv.slice(2);
if (!['open', 'video', 'audio', 'finalize', 'disk', 'journal', 'journal-queue', 'pipe', 'sink', 'hardware', 'baseline', 'relay', 'reserve', 'reserve-manifest', 'late-space'].includes(point)
    || !['10', '65', 'ride'].includes(seconds)) throw Error('Expected stall stage and 10, 65 or ride');
// ride: an 800 ms write stall the ISO write queue must absorb with no loss (Pro #1702).
const ride = seconds === 'ride';
const isolated = process.argv.includes('--isolated');
if (ride && (!isolated || !['video', 'audio'].includes(point))) throw Error('Use ride with the isolated video or audio stall');
const cancel = process.argv.includes('--cancel-open');
const manifestFailure = point === 'reserve-manifest';
const delayedJournal = point === 'journal' || point === 'journal-queue';
if (point === 'journal-queue' && (!isolated || seconds !== '10')) throw Error('Use the isolated queue drill with 10 seconds');
const capacity = point === 'reserve' || manifestFailure || point === 'late-space';
if (capacity && (!isolated || seconds !== '10')) throw Error('Use the isolated capacity drill with 10 seconds');
const eof = process.argv.includes('--eof');
const continueCapture = process.argv.includes('--continue');
const count = Number(process.argv.find(a => a.startsWith('--sources='))?.split('=')[1]
    ?? (point === 'baseline' ? 8 : 3));
if (![2, 3, 8].includes(count)) throw Error('Expected --sources=2, 3 or 8');
if (continueCapture && (!isolated || !['video', 'audio'].includes(point) || seconds !== '65'))
  throw Error('Use --continue with the isolated 65 second write stall');
if (point === 'relay' && !isolated) throw Error('Relay stall requires --isolated');
if (point === 'hardware' && !isolated) throw Error('Hardware refusal requires --isolated');
if (eof && point !== 'finalize') throw Error('Use --eof with the finalize fault');
if (cancel && point !== 'open') throw Error('Use --cancel-open with the open fault');
const root = resolve(isolated ? 'build/isolated-lab' : 'build/stall-lab');
const exe = join(root, 'bin/corevideo-edge-stall-lab.exe');
const out = join(root, 'runs');
mkdirSync(out, { recursive: true });
const dir = mkdtempSync(join(out, point + '-'));
const config = join(dir, 'lab.json');
writeFileSync(config, JSON.stringify({ displayName: 'Lab', filePrefix: 'lab' }));
const env = { ...process.env, LOCALAPPDATA: join(dir, 'profile'), COREVIDEO_FAKE_ENGINE_PARTICIPANTS: '9', COREVIDEO_FAKE_NO_CHURN: '1',
  COREVIDEO_FAKE_ENGINE_FPS: '30', COREVIDEO_FAKE_CLAP_MS: '2000', EDGE_LAB_STALL: point };
if (seconds === '65') env.EDGE_LAB_LONG = '1';
else delete env.EDGE_LAB_LONG;
if (ride) env.EDGE_LAB_STALL_MS = '800';
else delete env.EDGE_LAB_STALL_MS;
const start = performance.now();
const ms = () => Math.round(performance.now() - start);
const trace = { isolated, cancel, eof, count, continueCapture, progress: [], phases: [], point, seconds: ride ? 0.8 : Number(seconds), events: [], commands: [], samples: [], privateBytes: [], files: [] };
const save = () => writeFileSync(join(dir, 'trace.json'), JSON.stringify(trace, null, 2));
const child = spawn(exe, ['--fake', '--config', config], { windowsHide: true, env });
const closed = new Promise(res => child.once('close', res));
const watchdog = setTimeout(() => {
  trace.timeout = true;
  child.kill();
  save();
}, ((ride ? 1 : Number(seconds)) + 40) * 1000);
let state;
const control = new Control(child, s => {
  state = s;
  if (s.recording?.phase && s.recording.phase !== trace.phases.at(-1)?.phase)
    trace.phases.push({ phase: s.recording.phase, ms: ms() });
  if (s.recording?.phase === 'stopping')
    trace.progress.push({ ms: ms(), closed: s.recording.streams.filter(h => h.state === 'finalized').length,
      warning: Boolean(s.recording.warning) });
  if (s.recording?.active) trace.samples.push({ ms: ms(), frames: s.recording.streams.map(h => h.videoFrames) });
});
let pending = '';
child.stderr.setEncoding('utf8');
child.stderr.on('data', data => {
  const lines = (pending + data).split('\n');
  pending = lines.pop().slice(-4096);
  for (const line of lines) {
    const event = line.match(/\[(lab|iso-diag|iso-worker)\] (.*)/);
    if (event) trace.events.push({ ms: ms(), text: event[2].trim() });
  }
});
if (child.pid) {
  const sampler = spawn('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command',
    '$p=Get-Process -Id ' + child.pid + '; while (!$p.HasExited) { $p.Refresh(); $p.PrivateMemorySize64; Start-Sleep -Milliseconds 500 }'],
    { windowsHide: true, stdio: ['ignore', 'pipe', 'ignore'] });
  let buffer = '';
  sampler.stdout.on('data', data => {
    const lines = (buffer + data).split('\n');
    buffer = lines.pop();
    for (const line of lines) if (Number(line) > 0) trace.privateBytes.push({ ms: ms(), bytes: Number(line) });
  });
  sampler.on('error', () => { trace.samplerFailed = true; });
  closed.then(() => sampler.kill());
}
async function send(cmd, fields, allowFailure = false) {
  const sent = ms();
  const result = await control.send(cmd, fields);
  trace.commands.push({ cmd, sent, duration: ms() - sent, ok: result.ok });
  if (point === 'late-space' && cmd === 'record-start' && !result.error?.includes('Not enough disk space'))
    throw Error('Start refusal did not identify late capacity loss');
  if (!allowFailure && !result.ok) throw Error('Rejected ' + cmd);
}
async function until(test, label, limit = 15000) {
  const end = ms() + limit;
  while (!test()) {
    if (ms() > end) throw Error('Timeout waiting for ' + label);
    await control.sleep(50);
  }
}

try {
  await until(() => state?.phase === 'idle', 'idle');
  await send('join', { meeting: 'https://zoom.us/j/1234567890?pwd=fake' });
  await until(() => state?.phase === 'in-meeting' && state.participants.filter(p => p.videoOn).length >= count, 'roster');
  for (const p of state.participants.filter(p => !p.self && p.videoOn).slice(0, count))
    await send('subscribe', { participantId: p.id, on: true });
  await send('set-record-folder', { path: dir });
  await until(() => state.participants.filter(p => p.received?.receiving).length === count, 'media');
  if (capacity) await send('record-preflight', {mode:'quick', plannedMinutes:2, reserveBytes:2**31});
  const refused = point === 'late-space' || cancel || (isolated && ['open','disk'].includes(point) && seconds === '65');
  const begin = send('record-start', capacity ? {plannedMinutes:2, reserveBytes:2**31} : {}, refused);
  await Promise.all([begin, control.sleep(500).then(async () => {
    await send('state');
    if (!cancel) return;
    await until(() => trace.events.some(e => e.text.startsWith('begin open')), 'blocked open');
    const wrong = await control.send('record-stop', { expectedTakeId: 'other-take' });
    if (wrong.ok) throw Error('Stale stop accepted');
    const expectedTakeId = state.recording.takeId;
    await Promise.all([send('record-start', {}, true), send('record-stop', { expectedTakeId }, true),
      send('record-stop', { expectedTakeId }, true), send('state')]);
  })]);
  if (refused) {
    await send('state');
    if (state.recording.active || trace.commands.find(c => c.cmd === 'record-start').ok)
      throw Error('Unexpected partial start');
  } else {
    await until(() => state?.recording?.active && state.recording.streams.length === count, 'recording');
    if (point === 'journal-queue') {
      const takeId = state.recording.takeId;
      for (const label of ['First', 'Second']) await send('mark-take', {takeId, label});
      await until(() => state.recording.warnings?.some(w => w.includes('journal update took')), 'journal queue warning', 6000);
      if (!state.recording.active || (await control.send('mark-take', {takeId, label:'Late'})).ok)
        throw Error('Delayed queue stopped capture or accepted a late marker');
      await control.sleep(1000);
    } else if (capacity) {
      const rec = () => state.recording;
      const has = text => rec().warnings?.some(w => w.includes(text));
      await until(() => rec().remainingSeconds > 0 && rec().remainingSeconds < 600 &&
        has('Fewer than ten usable minutes'), 'urgent low capacity', 1500);
      trace.lowMs = rec().elapsedMs;
      await until(() => rec().remainingSeconds === 0 && has('Storage reserve reached'), 'reserve', 6000);
      trace.reserveMs = rec().elapsedMs;
      if (!manifestFailure) {
        await until(() => rec().remainingSeconds === undefined && has('drive offline'), 'lost volume', 6000);
        trace.offlineMs = rec().elapsedMs;
      }
      if (!rec().active || rec().phase !== 'recording' || trace.reserveMs > 6000 ||
          (trace.offlineMs && trace.offlineMs > 11500)) throw Error('Late warning or automatic stop');
    } else if (point === 'relay') {
      await send('set-feeds', {mode:'ndi'});
      await until(() => trace.events.some(e => e.text.startsWith('begin relay isolated')), 'blocked relay');
      const slot = () => state.feeds.slots.find(f => f.slot === 2);
      const initial = state.recording.streams.map(s => s.videoFrames);
      await send('state');
      await until(() => slot()?.state === 'failed' && slot().error?.includes('stalled'), 'relay warning', 7500);
      if (seconds === '65') {
        await until(() => slot()?.error?.includes('timed out'), 'relay isolation', 7000);
      }
      if (state.recording.streams.some((s,i) => s.videoFrames <= initial[i]) ||
          state.feeds.slots.some(f => f.slot !== 2 && !(f.framesSent > 0)))
        throw Error('Stalled relay interrupted a healthy output');
      const disable = ms();
      await send('set-feeds', {mode:'off'});
      await send('state');
      await until(() => !state.feeds.slots.length, 'relay release', 3000);
      trace.relayReleaseMs = ms() - disable;
      if (trace.commands.some(c => c.cmd === 'set-feeds' && c.duration > 1000))
        throw Error('Relay control blocked the node');
    } else if (continueCapture) {
      const slot = () => state.recording.streams.find(s => s.slot === 2);
      await until(() => slot()?.writerHeartbeatMs >= 5000 && slot()?.warning, 'writer warning', 12000);
      await until(() => slot()?.state === 'failed', 'watchdog', 30000);
      const healthy = () => state.recording.streams.filter(s => s.slot !== 2);
      const before = healthy().map(s => s.videoFrames);
      await control.sleep(2500);
      if (!state.recording.active || healthy().some((s, i) => s.videoFrames <= before[i] || s.state !== 'recording'))
        throw Error('Healthy writers stopped advancing');
      trace.siblingsAdvanced = true;
    } else await control.sleep(point === 'baseline' ? Number(seconds) * 1000 : 3500);
    await send('state');
    if (eof) {
      control.expectExit();
      child.stdin.end();
    } else if (manifestFailure) {
      const temp = join(state.recording.sessionDir, 'manifest.json.tmp');
      mkdirSync(temp);
      try { await send('record-stop', {}, true); }
      finally { rmdirSync(temp); }
    } else if (point === 'pipe') {
      // Fill the stdout pipe with forced snapshots before sending stop.
      child.stdout.pause();
      // Pad IDs so ordered replies alone fill the pipe even with state coalescing.
      for (let n = 0; n < 128; ++n)
        child.stdin.write(JSON.stringify({ id: 'x'.repeat(8192) + n, cmd: 'state' }) + '\n');
      const stop = send('record-stop', {}, true);
      const resume = delay(Number(seconds) * 1000).then(() => child.stdout.resume());
      await Promise.all([stop, resume]);
    } else {
      await Promise.all([send('record-stop', {}, true), control.sleep(250).then(() => send('state'))]);
    }
    await until(() => !state.recording.active && state.recording.streams.length === count, 'terminal state');
  }
  if (isolated && seconds === '65' && ['disk','journal'].includes(point)) {
    const result = trace.commands.find(c => c.cmd === (point === 'disk' ? 'record-start' : 'record-stop'));
    if (result.ok || result.duration > 60000 || !state.recording.busy || state.recording.phase !== 'incomplete')
      throw Error('Unbounded storage outcome or premature release');
    if ((await control.send('record-start')).ok) throw Error('Start accepted while storage still owned');
    await until(() => !state.recording.busy, 'late release', 45000);
    if (state.recording.phase !== 'incomplete') throw Error('Late completion overrode the timeout');
  }
  if (!eof) {
    await send('quit');
    child.stdin.end();
  }
  if (await closed !== 0) throw Error('Node failed to exit cleanly');
  clearTimeout(watchdog);
  for (const {slot, path, videoLost, videoDropped, audioLostPackets, encoder} of refused ? [] : state.recording.streams) {
    const measured = { slot, videoLost, videoDropped, audioLostPackets, encoder };
    trace.files.push(measured);
    try {
      const probe = runTool('ffprobe', ['-v','error','-show_entries','stream=codec_type,duration','-of','json',path]);
      for (const s of JSON.parse(probe.stdout).streams) measured[s.codec_type] = Number(s.duration);
      runTool('ffmpeg', ['-v','error','-xerror','-i',path,'-map','0:v:0','-map','0:a:0','-f','null','-']);
      measured.decodes = true;
    } catch { measured.decodes = false; }
  }
  if (!['pipe', 'baseline'].includes(point) && !trace.events.some(e => e.text.startsWith('begin ' + point + ' ')))
    throw Error('Stall was not exercised');
  if (!trace.privateBytes.length) throw Error('No memory samples');
  if (trace.files.some(f => f.slot !== 2 && (!f.decodes || !(f.audio > 0 && f.video > 0))))
    throw Error('Healthy file failed decode or endpoint measurement');
  if (!refused && trace.files.length !== count) throw Error('Incomplete stream inventory');
  const timedOut = isolated && seconds === '65' && ['audio','video','finalize','sink'].includes(point);
  const stop = trace.commands.find(c => c.cmd === 'record-stop');
  if (timedOut && ((!eof && (stop.ok || stop.duration > 33000)) || state.recording.streams.find(s => s.slot === 2)?.state !== 'failed'))
    throw Error('Worker timeout was not contained and reported');
  if (trace.phases.length && trace.commands.some(c => c.cmd === 'state' && c.duration > 1000))
    throw Error('State reply exceeded one second');
  if (cancel && (trace.phases.some(p => p.phase === 'recording') || trace.phases.at(-1)?.phase !== 'incomplete' ||
      trace.commands.filter(c => c.cmd === 'record-stop' && !c.ok).length !== 2 ||
      trace.commands.filter(c => c.cmd === 'record-start' && !c.ok).length !== 2))
    throw Error('Cancelled start produced an inconsistent outcome');
  if (point === 'pipe' && trace.phases.length && trace.files.some(f => f.video > 5))
    throw Error('Unread output delayed the media stop');
  if ((point === 'finalize' || point === 'sink') && trace.phases.length &&
      !trace.progress.some(p => p.closed === count - 1 && p.warning))
    throw Error('No delayed-writer warning with all healthy siblings closed');
  if (trace.phases.length && point !== 'pipe') {
    const ack = trace.phases.find(p => p.phase === 'stopping');
    if (!ack || (stop && (ack.ms < stop.sent || ack.ms - stop.sent > 1000)))
      throw Error('Missing or late stop acknowledgment');
  }
  if (point === 'hardware' && trace.files.find(f => f.slot === 2)?.encoder !== 'software')
    throw Error('Missing software fallback');
  if (manifestFailure && (stop.ok || state.recording.phase !== 'incomplete' ||
      !state.recording.warning?.includes('manifest.json'))) throw Error('Manifest failure masked by disk warning');
  if (!refused && !manifestFailure && !eof && !timedOut && isolated && !delayedJournal && !stop.ok)
    throw Error('Unexpected stop failure');
  if (isolated && trace.files.some(f => (!timedOut || f.slot !== 2) &&
      (!f.decodes || f.videoDropped || f.videoLost || f.audioLostPackets)))
    throw Error('Unexpected decoding failure or media loss in healthy files');
  if (delayedJournal && (stop.ok || state.recording.phase !== 'incomplete'))
    throw Error('A delayed journal must report an evidence gap');
  if (delayedJournal) {
    const session = state.recording.sessionDir;
    const manifest = JSON.parse(readFileSync(join(session, 'manifest.json'), 'utf8'));
    const events = readFileSync(join(session, 'take.events.jsonl'), 'utf8').trim().split('\n').map(line => JSON.parse(line));
    const last = events.at(-1);
    const entry = JSON.parse(readFileSync(join(env.LOCALAPPDATA, 'CoreVideoEdge', 'pending', manifest.takeId + '.json'), 'utf8'));
    trace.journalFlushMs = last.payload.priorWorstFlushMs;
    trace.journalCommitMs = last.payload.priorWorstCommitMs;
    trace.journalQueueMs = last.payload.priorWorstQueueMs;
    if (point === 'journal-queue') {
      if (!(trace.journalFlushMs < 2000 && trace.journalQueueMs >= 1000) ||
          events.filter(e => e.type === 'marker').map(e => e.payload.label).join(',') !== 'First,Second')
        throw Error('Missing queue-only delay or reordered markers');
    } else if (!(trace.journalFlushMs >= 2000)) throw Error('Write delay not measured');
    if (manifest.complete !== false || manifest.outcome.journalWarning !== 'flush-delayed' ||
        entry.takeId !== manifest.takeId || last.type !== 'incomplete' || last.takeId !== manifest.takeId ||
        !(trace.journalCommitMs > 2000 && last.payload.priorSlowestSeq > 0 && last.payload.priorSlowestCommitSeq > 0) ||
        manifest.outcome.priorWorstCommitMs !== trace.journalCommitMs ||
        manifest.outcome.priorWorstQueueMs !== trace.journalQueueMs ||
        manifest.outcome.priorWorstFlushMs !== trace.journalFlushMs) throw Error('Inconsistent delayed journal evidence');
  }
  trace.complete = true;
} finally {
  clearTimeout(watchdog);
  child.stdout.resume();
  if (child.exitCode === null && child.signalCode === null) child.kill();
  save();
  console.log(JSON.stringify({ run: dir.split(/[\\/]/).pop(), complete: Boolean(trace.complete),
    commands: trace.commands.filter(c => /state|record-(start|stop)/.test(c.cmd)),
    events: trace.events.filter(e => !e.text.includes('src=')), files: trace.files,
    journalCommitMs:trace.journalCommitMs, journalQueueMs:trace.journalQueueMs, journalFlushMs: trace.journalFlushMs, relayReleaseMs: trace.relayReleaseMs, lowMs: trace.lowMs, reserveMs: trace.reserveMs, offlineMs: trace.offlineMs,
    peakMiB: Math.round(Math.max(...trace.privateBytes.map(r => r.bytes)) / 1048576) }));
}

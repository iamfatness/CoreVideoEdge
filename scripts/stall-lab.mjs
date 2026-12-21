// Disposable fake node only. A completed measurement can include a FAILED deadline.
import { spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { Control, runTool } from './lib/validator-control.mjs';

const [point, seconds = '10'] = process.argv.slice(2);
if (!['open', 'video', 'audio', 'finalize', 'disk', 'pipe', 'sink', 'baseline'].includes(point)
    || !['10', '65'].includes(seconds)) throw Error('Expected stall stage and 10 or 65 seconds');
const isolated = process.argv.includes('--isolated');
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
const start = performance.now();
const ms = () => Math.round(performance.now() - start);
const trace = { isolated, point, seconds: Number(seconds), events: [], commands: [], samples: [], privateBytes: [], files: [] };
const save = () => writeFileSync(join(dir, 'trace.json'), JSON.stringify(trace, null, 2));
const child = spawn(exe, ['--fake', '--config', config], { windowsHide: true, env });
const closed = new Promise(res => child.once('close', res));
const watchdog = setTimeout(() => {
  trace.timeout = true;
  child.kill();
  save();
}, (Number(seconds) + 40) * 1000);
let state;
const control = new Control(child, s => {
  state = s;
  if (s.recording?.active) trace.samples.push({ ms: ms(), frames: s.recording.streams.map(h => h.videoFrames) });
});
let pending = '';
child.stderr.setEncoding('utf8');
child.stderr.on('data', data => {
  const lines = (pending + data).split('\n');
  pending = lines.pop().slice(-4096);
  for (const line of lines) {
    const event = line.match(/\[(lab|iso-diag)\] (.*)/);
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
  if (!allowFailure && !result.ok) throw Error('Rejected ' + cmd);
}
async function until(test, label, limit = 15000) {
  const end = ms() + limit;
  while (!test()) {
    if (ms() > end) throw Error('Timeout waiting for ' + label);
    await control.sleep(50);
  }
}
const count = point === 'baseline' ? 8 : 3;
try {
  await until(() => state?.phase === 'idle', 'idle');
  await send('join', { meeting: 'https://zoom.us/j/1234567890?pwd=fake' });
  await until(() => state?.phase === 'in-meeting' && state.participants.filter(p => p.videoOn).length >= count, 'roster');
  for (const p of state.participants.filter(p => !p.self && p.videoOn).slice(0, count))
    await send('subscribe', { participantId: p.id, on: true });
  await send('set-record-folder', { path: dir });
  await until(() => state.participants.filter(p => p.received?.receiving).length === count, 'media');
  const refused = isolated && point === 'open' && seconds === '65';
  const begin = send('record-start', {}, refused);
  await Promise.all([begin, control.sleep(500).then(() => send('state'))]);
  if (refused) {
    await send('state');
    if (state.recording.active || trace.commands.find(c => c.cmd === 'record-start').ok)
      throw Error('Unexpected partial start');
  } else {
    await until(() => state?.recording?.active && state.recording.streams.length === count, 'recording');
    await control.sleep(point === 'baseline' ? Number(seconds) * 1000 : 3500);
    await send('state');
    if (point === 'pipe') {
      // Fill the stdout pipe with forced snapshots before sending stop.
      child.stdout.pause();
      const snapshots = Array.from({ length: 128 }, () => control.send('state'));
      const stop = send('record-stop', {}, true);
      const resume = delay(Number(seconds) * 1000).then(() => child.stdout.resume());
      await Promise.all([...snapshots, stop, resume]);
    } else {
      await Promise.all([send('record-stop', {}, true), control.sleep(250).then(() => send('state'))]);
    }
    await until(() => !state.recording.active && state.recording.streams.length === count, 'terminal state');
  }
  await send('quit');
  child.stdin.end();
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
  if (timedOut && (stop.ok || stop.duration > 33000 || state.recording.streams.find(s => s.slot === 2)?.state !== 'failed'))
    throw Error('Worker timeout was not contained and reported');
  trace.complete = true;
} finally {
  clearTimeout(watchdog);
  child.stdout.resume();
  if (child.exitCode === null && child.signalCode === null) child.kill();
  save();
  console.log(JSON.stringify({ run: dir.split(/[\\/]/).pop(), complete: Boolean(trace.complete),
    commands: trace.commands.filter(c => /state|record-(start|stop)/.test(c.cmd)),
    events: trace.events.filter(e => !e.text.includes('src=')), files: trace.files,
    peakMiB: Math.round(Math.max(...trace.privateBytes.map(r => r.bytes)) / 1048576) }));
}

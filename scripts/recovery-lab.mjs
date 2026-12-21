// Interrupt only a fresh synthetic lab child. No paths, SDK or credentials accepted.
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { createHash } from 'node:crypto';
import { mkdirSync, mkdtempSync, createReadStream, readdirSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { Control, scanReleasedTake } from './lib/validator-control.mjs';

const lab = resolve('build/isolated-lab');
const exe = join(lab, 'bin/corevideo-edge-stall-lab.exe');
const runs = join(lab, 'runs');
mkdirSync(runs, {recursive: true});

async function hashes(dir) {
  const values = {};
  for (const file of readdirSync(dir).sort()) {
    const hash = createHash('sha256');
    for await (const bytes of createReadStream(join(dir, file))) hash.update(bytes);
    values[file] = hash.digest('hex');
  }
  return values;
}

async function scenario(stage) {
  const root = mkdtempSync(join(runs, 'interruption-'));
  const config = join(root, 'lab.json');
  writeFileSync(config, JSON.stringify({displayName: 'Lab', filePrefix: 'interrupted'}));
  const env = { ...process.env, LOCALAPPDATA: join(root, 'profile'), COREVIDEO_FAKE_ENGINE_PARTICIPANTS: '9',
    COREVIDEO_FAKE_NO_CHURN: '1', COREVIDEO_FAKE_ENGINE_FPS: '30', EDGE_LAB_STALL: stage,
    COREVIDEO_FAKE_ROOM_MOVE_AT_MS: stage === 'room' ? '6500' : '0' };
  delete env.EDGE_LAB_LONG;
  const copying = stage === 'backup-readback';
  async function run(work) {
    const child = spawn(exe, ['--fake', '--config', config], {env, windowsHide:true, stdio:['pipe','pipe','pipe']});
    const exit = once(child, 'close');
    const timer = setTimeout(() => child.kill(), copying ? 60000 : 30000);
    let state, injected = false, tail = '';
    child.stderr.setEncoding('utf8');
    child.stderr.on('data', chunk => {
      tail = (tail + chunk).slice(-8192);
      if (tail.includes('[lab] begin ' + stage + (copying ? ' 10' : ' isolated'))) injected = true;
    });
    const client = new Control(child, s => {state = s;}, 12000);
    async function until(test) {
      const deadline = performance.now() + 12000;
      while (!test(state, injected)) {
        if (performance.now() > deadline) throw Error('Timed out before ' + stage);
        await client.sleep(25);
      }
    }
    try {
      await until(s => s?.phase === 'idle');
      await work(client, until, child);
      await exit;
    } finally {
      clearTimeout(timer);
      if (child.exitCode === null && !child.signalCode) child.kill();
    }
  }

  let takeId;
  await run(async (client, until, child) => {
    const send = async (cmd, fields) => assert.ok((await client.send(cmd, fields)).ok, cmd);
    await send('join', {meeting:'https://zoom.us/j/1234567890?pwd=fake'});
    let picks;
    await until(s => s.phase === 'in-meeting' && (picks = s.participants?.filter(p => !p.self && p.videoOn))?.length >= 2);
    for (const p of picks.slice(0, 2)) await send('subscribe', {participantId:p.id, on:true});
    await until(s => s.participants.filter(p => p.received?.receiving).length === 2);
    await send('set-record-folder', {path:root});
    if (stage === 'open') child.stdin.write('{"cmd":"record-start","id":"interrupt"}\n');
    else {
      await send('record-start');
      await until(s => s.recording.active && s.recording.elapsedMs >= 3000);
      if (stage === 'finalize') child.stdin.write('{"cmd":"record-stop","id":"interrupt"}\n');
    }
    if (copying) {
      assert.ok(env.COREVIDEO_FFMPEG_DIR, 'Set COREVIDEO_FFMPEG_DIR to the test tool directory');
      await send('record-stop');
      const original = join(root, readdirSync(root).find(n => n.startsWith('interrupted-')));
      const before = await hashes(original);
      const listing = await client.send('list-recovery', {root:original});
      const take = listing.recovery.takes.find(t => t.directory === original);
      assert.ok(take?.takeId);
      const destination = mkdtempSync(join(root, 'handoff-'));
      const task = await client.send('backup-take', {takeId:take.takeId, destination});
      assert.ok(task.ok);
      await until((s, blocked) => blocked && s.mediaJob?.status === 'copying');
      assert.ok(readdirSync(destination).some(name => name.endsWith('.partial')));
      const started = performance.now();
      await send('record-start');
      await until(s => s.recording.active && s.recording.takeId !== take.takeId);
      const delay = performance.now() - started;
      assert.ok(delay < 5000, 'take start waited for background work');
      await until(s => s.mediaJob?.jobId === task.jobId && s.mediaJob.status === 'cancelled');
      assert.deepEqual(readdirSync(destination), []);
      await until(s => s.recording.active && s.recording.streams.length === 2 &&
        s.recording.streams.every(f => f.videoFrames > 100 && !f.videoLost && !f.videoDropped && !f.audioLostPackets));
      await send('record-stop');
      assert.deepEqual(await hashes(original), before);
      await send('quit');
      child.stdin.end();
      console.log('PASS new take in', Math.round(delay), 'ms during blocked backup readback, no publication or source change');
      return;
    }
    await until((s, blocked) => {
      takeId = s.recording.takeId;
      if (stage === 'room') return s.movingRooms && s.recording.active;
      if (stage === 'capture') return s.recording.active;
      return blocked && s.recording.phase === (stage === 'open' ? 'opening' : 'stopping');
    });
    assert.ok(takeId);
    client.expectExit();
    assert.ok(child.kill());
  });

  if (copying) return;
  const original = join(root, readdirSync(root).find(name => name.startsWith('interrupted-')));
  const before = await hashes(original);
  assert.ok(before['take.events.jsonl']);
  for (let i = 0; i < 2; ++i) await run(async (client, _, child) => {
    const result = await scanReleasedTake(client, root);
    assert.ok(result.ok && !result.recovery.rejected && !result.recovery.skippedLocked && !result.recovery.truncated);
    assert.equal(result.recovery.takes.length, 1);
    const [row] = result.recovery.takes;
    assert.equal(row.directory, original);
    assert.equal(row.takeId, takeId);
    assert.equal(row.status, 'incomplete');
    assert.equal(row.slots.length, 2);
    assert.ok(row.indexed);
    assert.ok((await client.send('quit')).ok);
    child.stdin.end();
  });
  if (stage === 'capture' && process.argv.includes('--copy-full')) {
    const target = mkdtempSync(join(root, 'full-'));
    env.COREVIDEO_FFMPEG_DIR = process.env.COREVIDEO_FFMPEG_DIR;
    assert.ok(env.COREVIDEO_FFMPEG_DIR, 'Set COREVIDEO_FFMPEG_DIR to a trusted FFmpeg 8 folder');
    env.EDGE_LAB_STALL = 'copy-full';
    await run(async (client, until, child) => {
      assert.ok((await client.send('list-recovery', {root:original})).ok);
      const start = await client.send('recover-copy', {takeId, destination:target});
      assert.ok(start.ok);
      await until(s => s.mediaJob?.jobId === start.jobId && s.mediaJob.status === 'partial' &&
        s.mediaJob.files.length === 2 && s.mediaJob.files.every(f => f.status === 'remux-failed'));
      assert.ok((await client.send('quit')).ok);
      child.stdin.end();
    });
    assert.deepEqual(readdirSync(target), []);
    console.log('PASS injected short write and disk-full error, no output published');
  }
  assert.deepEqual(await hashes(original), before);
  console.log('PASS', stage, 'two restarts, one pending take, original hashes unchanged');
}

if (process.argv.includes('--backup-preempt')) await scenario('backup-readback');
else for (const stage of ['open', 'capture', 'room', 'finalize']) await scenario(stage);

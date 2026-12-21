import { rehearsalProfile, matchesRehearsal } from '../lib/rehearsal-profile.mjs';
import { evaluatePairedSlates } from '../lib/paired-slates.mjs';
import { growth } from '../lib/recording-resources.mjs';
import { roomMoveTime, compareSlates, flashDetector, flashPictures } from '../lib/slate-analysis.mjs';
import test from 'node:test';
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { Control, DiagnosticTail, runTool, scanReleasedTake } from '../lib/validator-control.mjs';

test('post-crash scans retry only one explicit lock and preserve missing and rejected results', async () => {
  const locked = {ok:true, recovery:{takes:[], skippedLocked:1, rejected:0, truncated:false}};
  const found = {ok:true, recovery:{takes:[{status:'incomplete'}], skippedLocked:0, rejected:0}};
  const replies = [locked, locked, found];
  let waits = 0;
  const client = {send:async () => replies.shift() ?? locked, sleep:async () => { ++waits; }};
  assert.equal(await scanReleasedTake(client, 'fixture'), found);
  assert.equal(waits, 2);
  for (const change of [{skippedLocked:0}, {skippedLocked:2}, {rejected:1}, {truncated:true}]) {
    const reply = {ok:true, recovery:{...locked.recovery, ...change}};
    replies.push(reply);
    assert.equal(await scanReleasedTake(client, 'fixture'), reply);
  }
  assert.equal(waits, 2);
  await assert.rejects(scanReleasedTake(client, 'fixture'), /ownership persisted/);
  assert.equal(waits, 42);
});

function mock(t, code, onState = () => {}, timeoutMs = 3000) {
  const child = spawn(process.execPath, ['-e', code], { windowsHide: true });
  t.after(() => { if (child.exitCode === null) child.kill(); });
  return new Control(child, onState, timeoutMs);
}

test('state and out-of-order replies stay separate', async t => {
  let phase;
  const control = mock(t, `
    console.log(JSON.stringify({type:'state', phase:'idle'}));
    let data = '';
    process.stdin.on('data', chunk => {
      data += chunk;
      if (data.trim().split('\\n').length < 2) return;
      for (const line of data.trim().split('\\n').reverse()) {
        const {cmd,id} = JSON.parse(line);
        console.log(JSON.stringify({type:'result', id, cmd}));
      }
    });
  `, state => { phase = state.phase; });
  const pair = await Promise.all([control.send('one'), control.send('two')]);
  assert.deepEqual(pair.map(r => r.cmd), ['one', 'two']);
  assert.equal(phase, 'idle');
});

test('partial command shutdown rejects all pending calls', async t => {
  const control = mock(t, "process.stdin.once('data', () => process.exit(3))");
  await Promise.all(['open', 'stop'].map(cmd =>
    assert.rejects(control.send(cmd), new RegExp(cmd + ': Node exited unexpectedly'))));
});

test('a hung command expires and names the operation', async t => {
  const control = mock(t, 'process.stdin.resume()', undefined, 150);
  await assert.rejects(control.send('record-stop'), /record-stop: Command deadline exceeded/);
});

test('malformed output fails without reflecting its content', async t => {
  const control = mock(t, "console.log('private-input'); process.stdin.resume()");
  await assert.rejects(control.send('join'), { message: 'join: Malformed node JSON' });
});

test('missing tools and stalled subprocesses have explicit errors', () => {
  assert.throws(() => runTool('missing-edge-qa-tool-1453', []), /ENOENT/);
  assert.throws(() => runTool(process.execPath, ['-e', 'setInterval(()=>{},1000)'], { timeout: 200 }), /ETIMEDOUT/);
});

test('split secrets are detected even when log history rotates', () => {
  const tail = new DiagnosticTail('sensitive', 80);
  tail.append('before sens');
  tail.append('itive after');
  assert.equal(tail.leaked, true);
  assert.equal(tail.text, 'before [redacted] after');
  tail.append('x'.repeat(200));
  assert.equal(tail.text.length, 80);
  assert.equal(tail.leaked, true);
});

test('a converted flash survives a grid collision, without merging separate pulses', () => {
  assert.equal(flashPictures(30,0), 1);
  assert.equal(flashPictures(30,30), 2);
  assert.equal(flashPictures(60,30), 3);
  const detector = flashDetector();
  const grid = new Map();
  for (const [index, time] of [1, 1.015, 1.05].entries())
    grid.set(Math.round(time * 30), index < flashPictures(30,30) ? 235 : 100);
  for (const [frame, luma] of grid) detector.observe(frame / 30, luma);
  detector.observe(1.10, 235);
  detector.observe(1.13, 235);
  assert.deepEqual(detector.times, [1,1.10]);
  assert.ok(compareSlates([{video:detector.times, audio:[1]}], 1.2).extra > 0);
});

test('routine moves avoid the clap boundary and exact-timing drills preserve missing events', () => {
  for (let duration = 20; duration <= 60; ++duration)
    assert.equal(roomMoveTime(duration) % 2000, 1000);
  assert.equal(roomMoveTime(25, '16000'), 16000);
  assert.throws(() => roomMoveTime(25, 'NaN'));
  const cut = {video:[1,3,5,11,13], audio:[1,3,11,13]};
  assert.equal(compareSlates([cut], 14, [[5.03,10.5]]).missing, 1);
});

test('slate comparison counts missing, extra and late events throughout the take', () => {
  const base = {video: [1,3,5,7,9], audio: [1,3,5,7,9]};
  const late = {...base, video: [1,3,5.1,7,9]};
  const result = compareSlates([base, late], 10);
  assert.equal(result.count, 5);
  assert.ok(result.maxSpread > 99);
  assert.ok(late.skews[2] < -99);
  assert.equal(compareSlates([{...base, audio: [1,3,7,9]}], 10).missing, 1);
  assert.equal(compareSlates([{...base, audio: [1,3,5,5.1,7,9]}], 10).extra, 1);
  const cut = {video: [1,3,9], audio: [1,3,9]};
  assert.equal(compareSlates([cut], 10).missing, 2);
  assert.equal(compareSlates([cut], 10, [[4,8]]).missing, 0);
  assert.equal(compareSlates([base, {...cut, silent: true, audio: []}], 10).missing, 2);
});

test('resource review excludes warmup and catches growth and incomplete windows', () => {
  const samples = Array.from({length:720}, (_,i) => ({utc: i * 5000, processes: [
    {pid:10, privateBytes:i < 120 ? 9999 : 100, handles:20}]}));
  const stable = growth(samples,0,3600000);
  assert.equal(stable.status, 'pass');
  assert.deepEqual(stable.medians[0].privateBytes, [100,100,100,100,100]);
  assert.deepEqual(stable.medians[0].counts, [120,120,120,120,120]);
  samples[125].processes[0].privateBytes = null;
  assert.equal(growth(samples,0,3600000).warnings[0].issue, 'invalid counter');
  samples[125].processes[0].privateBytes = 100;
  assert.equal(growth(samples,0,600000).status, 'untested');
  assert.equal(growth(samples.slice(240),0,3600000).status, 'review');
  samples.forEach((s,i) => { s.processes[0].privateBytes += Math.floor(i/120); });
  assert.equal(growth(samples,0,3600000).warnings[0].monotonic, true);
  for (const s of samples.slice(600)) s.processes[0].handles = 23;
  assert.equal(growth(samples,0,3600000).warnings.length, 2);
});

test('resource review measures the actual last ten minutes of an uneven show', () => {
  const samples = Array.from({length:780}, (_,i) => ({utc:i * 5000, processes:[
    {pid:10, privateBytes:i >= 720 ? 130 : 100, handles:20}]}));
  const report = growth(samples, 0, 3900000);
  assert.equal(report.status, 'review');
  assert.deepEqual(report.medians[0].privateBytes, [100,100,100,100,100]);
  assert.equal(report.medians[0].finalWindow.privateBytes, 115);
  assert.equal(report.warnings[0].monotonic, false);
  assert.equal(growth(samples.slice(0,720), 0, 3900000).warnings[0].issue, 'missing samples or process change');
  samples.forEach(s => { s.processes[0].privateBytes = 100; });
  assert.equal(growth(samples, 0, 3900000).status, 'pass');
});

function pairedWorksheet() {
  const times = offset => Object.fromEntries(['start','middle','end'].map((name,i) =>
    [name, {videoUs:offset + i*10000000, audioUs:offset + i*10000000 + 750}]));
  return {schemaVersion:1, expectedSlots:[1,3], limits:{avUs:2000, cameraUs:5000, driftUs:1000},
    pairs:[{slot:3, edge:times(3000), pro:times(903000)}, {slot:1, edge:times(0), pro:times(900000)}]};
}

test('paired slates preserve recorder offset and detect intermediate drift and spread', () => {
  const input = pairedWorksheet();
  let report = evaluatePairedSlates(input);
  assert.ok(report.withinLimits);
  assert.equal(report.pairs[0].slot, 1);
  assert.equal(report.pairs[0].observations.end.videoOffsetUs, 900000);
  assert.equal(report.pairs[0].observations.end.audioDriftUs, 0);
  assert.equal(report.cameraSpreadUs.middle.edge, 3000);
  input.pairs[0].pro.middle.videoUs += 1000;
  assert.ok(evaluatePairedSlates(input).withinLimits);
  input.pairs[0].pro.middle.videoUs += 2000;
  report = evaluatePairedSlates(input);
  assert.equal(report.withinLimits, false);
  assert.ok(report.failures.includes('S3 middle video drift'));
  assert.ok(report.failures.includes('S3 middle Pro A/V'));
  assert.ok(report.failures.includes('pro middle camera spread'));
});

test('slate comparison requires exact, complete, increasing data and supplied limits', () => {
  for (const edit of [
    i => delete i.limits, i => i.pairs.pop(), i => i.pairs[1].slot = 3,
    i => i.expectedSlots[0] = 3, i => delete i.pairs[0].edge.middle.audioUs,
    i => i.pairs[0].edge.start.videoUs = -1, i => i.pairs[0].pro.end.audioUs = 100,
    i => i.pairs[0].edge.end.audioUs = null, i => i.limits.avUs = 0.5,
    i => i.pairs[0].guest = 'private'
  ]) {
    const input = pairedWorksheet();
    edit(input);
    assert.throws(() => evaluatePairedSlates(input));
  }
});

test('rehearsal evidence is specific to the destination, build, devices and armed load', () => {
  const live = {tools:{commit:'revision', build:{node:'abc'}, node:'n', ffmpeg:'ff', ffprobe:'p'},
    sample:{drivers:['driver1'], logicalProcessors:8}, destination:process.cwd(),
    slots:[{slot:1, present:true, iso:true, fps:30, resolution:1080, name:'guest-private'}],
    settings:{sources:1, software:false, feeds:'ndi', bitrate:18, formatHeight:1080, minutes:120}};
  const profile = rehearsalProfile(live);
  assert.ok(!JSON.stringify(profile).includes('guest-private'));
  assert.ok(!JSON.stringify(profile).includes(JSON.stringify(process.cwd())));
  const report = {schemaVersion:1, passed:true, engine:'fake', rehearsal:true, tools:{dirty:false},
    profile:{seconds:60}, storage:{fits:true, missedDeadlines:0}, resources:{samples:12},
    encoders:[{slot:1, encoder:'hardware', videoLost:0, videoDropped:0, audioLostPackets:0}],
    rehearsalProfile:JSON.parse(JSON.stringify(profile))};
  assert.ok(matchesRehearsal(report, profile));
  for (const change of [
    p => p.tools.commit = 'next', p => p.tools.build.node = 'changed', p => p.sample.drivers.push('driver2'),
    p => p.destination = 'scripts', p => p.settings.bitrate++, p => p.slots[0].slot++,
    p => p.slots[0].fps++, p => p.settings.feeds = 'srt', p => p.settings.formatHeight = 720,
    p => p.settings.minutes--, p => p.settings.software = true,
  ]) {
    const next = structuredClone(live);
    change(next);
    assert.equal(matchesRehearsal(report, rehearsalProfile(next)), false);
  }
  for (const change of [r => r.tools.dirty = true, r => r.passed = false, r => r.profile.seconds = 59,
    r => r.storage.missedDeadlines++, r => r.encoders[0].videoDropped++, r => r.encoders[0].encoder = 'software']) {
    const prior = structuredClone(report);
    change(prior);
    assert.equal(matchesRehearsal(prior, profile), false);
  }
  live.slots[0].iso = false;
  assert.throws(() => rehearsalProfile(live));
});

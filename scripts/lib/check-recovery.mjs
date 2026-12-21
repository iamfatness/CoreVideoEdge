import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import { once } from 'node:events';
import { createReadStream, mkdirSync, mkdtempSync, readFileSync, readdirSync, realpathSync, writeFileSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { Control, runTool } from './validator-control.mjs';

async function hashes(dir) {
  const values = {};
  for (const file of readdirSync(dir).sort()) {
    const hash = createHash('sha256');
    for await (const chunk of createReadStream(join(dir, file))) hash.update(chunk);
    values[file] = hash.digest('hex');
  }
  return values;
}

// Only called on the validator's private synthetic take. The production
// node never searches the current directory or PATH for verification tools.
export async function checkRecovery(exe, profile, original, takeId, check) {
  const scratch = mkdtempSync(join(dirname(original), 'copies-'));
  const before = await hashes(original);
  const tool = runTool('where.exe', ['ffmpeg.exe'], {encoding:'utf8'}).stdout.split(/\r?\n/)[0];
  const tools = dirname(realpathSync(tool));

  async function session(folder, work) {
    const child = spawn(exe, ['--fake'], {
      env: {...profile, COREVIDEO_FFMPEG_DIR:folder}, windowsHide:true, stdio:['pipe','pipe','ignore'],
    });
    const closed = once(child, 'close');
    let job;
    const client = new Control(child, s => {job = s.mediaJob;}, 15000);
    const timeout = setTimeout(() => child.kill(), 120000);
    try {
      const list = await client.send('list-recovery', {root:original});
      assert.ok(list.ok && list.recovery.takes.some(t => t.takeId === takeId));
      const execute = async (destination, cancel = false, id = takeId, backup = false) => {
        const command = backup ? 'backup-take' : destination ? 'recover-copy' : 'verify-take';
        const start = await client.send(command, {takeId:id, destination});
        assert.ok(start.ok && start.jobId);
        if (cancel) {
          assert.equal((await client.send('cancel-job', {jobId:'stale'})).ok, false);
          assert.ok((await client.send('cancel-job', {jobId:start.jobId})).ok);
        }
        while (job?.jobId !== start.jobId || ['queued','decoding','remuxing','checking-copy','copying'].includes(job.status))
          await client.sleep(25);
        return job;
      };
      await work(client, execute);
      await client.send('quit');
      child.stdin.end();
      assert.equal((await closed)[0], 0);
    } finally {
      clearTimeout(timeout);
      if (child.exitCode === null && !child.signalCode) child.kill();
    }
  }

  await session(join(scratch, 'absent'), async (_, execute) => {
    assert.equal((await execute()).status, 'unavailable');
  });
  check(true, 'missing media tools reported as verification unavailable');
  await session(tools, async (client, execute) => {
    assert.equal((await client.send('verify-take', {takeId:'unlisted'})).ok, false);
    assert.equal((await execute(original)).status, 'failed');
    const pending = mkdtempSync(join(scratch, 'cancel-'));
    assert.equal((await execute(pending, true)).status, 'cancelled');
    assert.deepEqual(readdirSync(pending), []);
    assert.deepEqual(await hashes(original), before);
    check(true, 'unlisted ID, source destination and stale cancel refused, cancellation preserved originals');
    const verify = await execute();
    assert.equal(verify.status, 'verified', verify.message);
    assert.ok(verify.files.length > 0);
    for (const file of verify.files) {
      assert.equal(file.source.tracks.length, 2);
      assert.ok(file.source.tracks.every(t => t.decoded && t.endpointUs > 0));
    }
    const target = mkdtempSync(join(scratch, 'recovered-'));
    const recover = await execute(target);
    assert.equal(recover.status, 'verified', recover.message);
    assert.equal(recover.files.length, verify.files.length);
    const published = await hashes(target);
    assert.equal(Object.keys(published).length, verify.files.length);
    for (const file of recover.files) {
      assert.ok(published[file.file]);
      assert.equal(file.copy.status, 'verified');
      assert.equal(file.copy.tracks.length, 2);
      for (const [i, t] of file.copy.tracks.entries()) {
        assert.ok(t.decoded && t.frames >= file.source.tracks[i].frames);
        assert.ok(t.endpointUs >= file.source.tracks[i].endpointUs - 1000);
      }
    }
    assert.equal((await execute(target)).status, 'failed');
    assert.deepEqual(await hashes(target), published);
    assert.deepEqual(await hashes(original), before);
    check(true, 'full source and copy decode, endpoint comparison, collision refusal and original hashes');
    const backup = mkdtempSync(join(scratch, 'backup-'));
    if (JSON.parse(readFileSync(join(original,'manifest.json'),'utf8')).complete) {
      const copy = (path, cancel=false) => execute(path, cancel, takeId, true);
      assert.equal((await copy(backup, true)).status, 'cancelled');
      assert.deepEqual(readdirSync(backup), []);
      assert.equal((await copy(original)).status, 'failed');
      const job = await copy(backup);
      assert.equal(job.status, 'verified', job.message);
      assert.ok(['shared','unknown'].includes(job.disks));
      const report = JSON.parse(readFileSync(join(backup,'take-report.json'),'utf8'));
      assert.equal(report.independentRecorderVerified, false);
      assert.equal(report.files.length, verify.files.length);
      assert.ok(!/meetingId|zoomUserIds|persistentId|zoom\.us/i.test(JSON.stringify(report)));
      if (readFileSync(join(original,'take.events.jsonl'),'utf8').includes('"marker"'))
        assert.ok(report.timeline.some(e => e.type === 'marker' && e.label === 'Slate 1'));
      const copied = await hashes(backup);
      for (const file of report.files) {
        assert.equal(file.sha256, before[file.file]);
        assert.equal(file.sha256, copied[file.file]);
        assert.ok(file.inputWidth > 0 && file.inputHeight > 0 && file.source.tracks.length === 2);
        assert.ok(Number.isSafeInteger(file.encoderBacklogPeak) && Number.isSafeInteger(file.cadenceSkipped));
        for (const track of file.source.tracks) {
          assert.ok(track.decoded && track.durationUs > 0 && Number.isSafeInteger(track.startUs));
          assert.equal(track.durationUs, track.endpointUs - track.startUs);
          if (track.format.codec_type === 'video') assert.ok(track.format.avg_frame_rate);
        }
      }
      assert.equal((await copy(backup)).status, 'verified');
      assert.deepEqual(await hashes(backup), copied);
      const conflict = mkdtempSync(join(scratch,'conflict-'));
      const file = report.files.at(-1).file;
      writeFileSync(join(conflict,file), 'bad copy');
      const bad = await copy(conflict);
      assert.equal(bad.status,'partial');
      assert.ok(bad.files.some(f => f.status === 'hash-mismatch'));
      assert.equal(readFileSync(join(conflict,file),'utf8'),'bad copy');
      assert.ok(!readdirSync(conflict).some(f => f.endsWith('.partial') || f === 'take-report.json'));
      assert.deepEqual(await hashes(original), before);
      check(true,'backup decode, cancellation, hashes, report, shared disk warning, retry and mismatch refusal');
    } else {
      assert.equal((await client.send('backup-take',{takeId,destination:backup})).ok,false);
      check(true,'incomplete take refused for verified handoff');
    }
    const broken = join(scratch, 'damaged');
    mkdirSync(broken);
    writeFileSync(join(broken, 'ISO-01-Empty.mp4'), 'unreadable');
    runTool('ffmpeg', ['-nostdin','-v','error','-f','lavfi','-i','sine=frequency=440:duration=1',
      '-c:a','aac','-n',join(broken, 'ISO-02-Audio.mp4')]);
    const invalid = await client.send('list-recovery', {root:broken});
    const orphan = invalid.recovery.takes.find(t => t.directory === broken);
    assert.equal(orphan.status, 'orphan');
    const result = await execute(undefined, false, orphan.takeId);
    assert.equal(result.status, 'partial');
    assert.deepEqual(result.files.map(f => f.status).sort(), ['partial','unreadable']);
    check(true, 'unreadable and single-track media cannot pass verification');
  });
}

import test from 'node:test';
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { Control, DiagnosticTail, runTool } from '../lib/validator-control.mjs';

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

import { spawnSync } from 'node:child_process';
import { performance } from 'node:perf_hooks';
import { setTimeout as delay } from 'node:timers/promises';

// Keep the node's results separate from replaceable state. Never include a
// command payload or a malformed stdout line in an error (both can be private).
export class Control {
  #next = 1;
  #pending = new Map();
  #failure;
  #child;
  #timeout;
  #expectedExit = false;
  #buffer = '';

  constructor(child, onState, timeoutMs = 90_000) {
    this.#child = child;
    this.#timeout = timeoutMs;
    child.once('error', e => this.#fail(new Error('Node launch failed: ' + e.code)));
    child.stdin.on('error', e => this.#fail(new Error('Node input failed: ' + e.code)));
    child.stdout.on('error', e => this.#fail(new Error('Node output failed: ' + e.code)));
    child.once('close', (code, signal) => {
      if (!this.#expectedExit || this.#pending.size)
        this.#fail(new Error('Node exited unexpectedly (' + (signal ?? code) + ')'));
    });
    child.stdout.setEncoding('utf8');
    child.stdout.on('data', chunk => {
      if (this.#failure) return;
      this.#buffer += chunk;
      const lines = this.#buffer.split('\n');
      this.#buffer = lines.pop();
      if (this.#buffer.length > 4 * 1024 * 1024) return this.#fail(new Error('Oversize node output'));
      for (const line of lines) {
        if (!line.trim()) continue;
        let message;
        try { message = JSON.parse(line); }
        catch { return this.#fail(new Error('Malformed node JSON')); }
        if (message?.type === 'state') onState(message, line);
        if (message?.type === 'result') this.#pending.get(message.id)?.finish(message);
      }
    });
  }

  #fail(error) {
    this.#failure ??= error;
    for (const request of this.#pending.values()) request.fail(this.#failure);
  }

  assertHealthy() {
    if (this.#failure) throw this.#failure;
  }

  expectExit() { this.#expectedExit = true; }

  async send(cmd, fields = {}) {
    this.assertHealthy();
    if (cmd === 'quit') this.expectExit();
    const id = String(this.#next++);
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => this.#fail(new Error('Command deadline exceeded')), this.#timeout);
      const clear = () => { clearTimeout(timer); this.#pending.delete(id); };
      this.#pending.set(id, {
        finish: result => { clear(); resolve(result); },
        fail: error => { clear(); reject(new Error(cmd + ': ' + error.message)); },
      });
      try { this.#child.stdin.write(JSON.stringify({ ...fields, cmd, id }) + '\n'); }
      catch { this.#fail(new Error('Could not write node command')); }
    });
  }

  async sleep(ms) {
    const end = performance.now() + ms;
    for (;;) {
      this.assertHealthy();
      const remaining = end - performance.now();
      if (remaining <= 0) return;
      await delay(Math.min(100, Math.ceil(remaining)));
    }
  }
}

// A killed controller can exit before Windows releases the writer job.
// Only wait for an explicitly locked, single synthetic take. A missing,
// rejected or ambiguous result must fail immediately.
export async function scanReleasedTake(client, root) {
  for (let attempt = 0; ; ++attempt) {
    const reply = await client.send('list-recovery', { root });
    const report = reply.recovery;
    if (!reply.ok || report?.takes?.length !== 0 || report.skippedLocked !== 1 ||
        report.rejected !== 0 || report.truncated) return reply;
    if (attempt === 0) console.log('Recovery scan waiting for one locked take after node exit');
    if (attempt >= 40) throw Error('Writer ownership persisted across 40 recovery retries');
    await client.sleep(50);
  }
}

export function runTool(command, args, options = {}) {
  const result = spawnSync(command, args, {
    windowsHide: true, timeout: 60_000, maxBuffer: 4 * 1024 * 1024, ...options,
  });
  if (result.error || result.status !== 0)
    throw new Error(command + ' failed (' + (result.error?.code ?? result.signal ?? result.status) + ')');
  return result;
}

// Detect a split passphrase before truncating diagnostics. Keep only the tail
// of the log, with enough carry to redact a match spanning two chunks.
export class DiagnosticTail {
  #carry = '';
  #text = '';
  #secret;
  #limit;
  leaked = false;

  constructor(secret, limit = 1024 * 1024) {
    this.#secret = secret;
    this.#limit = limit;
  }

  append(chunk) {
    const text = this.#carry + chunk;
    if (text.includes(this.#secret)) this.leaked = true;
    this.#carry = this.#secret.length > 1 ? text.slice(1 - this.#secret.length) : '';
    this.#text += chunk;
    if (this.#text.length > 2 * this.#limit + this.#secret.length)
      this.#text = this.#text.slice(-this.#limit - this.#secret.length);
  }

  get text() { return this.#text.replaceAll(this.#secret, '[redacted]').slice(-this.#limit); }
}

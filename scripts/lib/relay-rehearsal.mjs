import { spawn } from 'node:child_process';
import { join } from 'node:path';
import { existsSync } from 'node:fs';
import { runTool } from './validator-control.mjs';

// Synthetic reception only. Use a separate process per slot, bound to loopback
// for SRT. The node must continue writing when one receiver goes away.
export async function startReceivers({mode, state, send, check, waitFor, sleep, listeners, seconds, fps,
                                       cycle, srtSoftware, isoHardware, bin, outDir, secret, ffprobe, leaked}) {
  const ndi = mode === 'ndi';
  const slots = state().subscriptions.map(s => s.slot);
  const all = [];
  const feeds = () => state().feeds?.slots ?? [];
  const status = slot => feeds().find(f => f.slot === slot);
  const connected = f => f?.state === 'sending' && (ndi ? f.receivers >= 1 : f.connected);
  const complete = () => slots.every(slot => connected(status(slot)));
  function receive(slot, length, phase) {
    const port = 20000 + slot - 1;
    const file = join(outDir, 'srt-' + slot + '-' + phase + '.ts');
    const executable = ndi ? join(bin, 'corevideo-edge-ndi-probe.exe') : 'ffmpeg';
    const args = ndi ? ['--name', status(slot).target, '--seconds', String(length)] :
      ['-nostdin', '-v', 'error', '-n', '-i',
       'srt://127.0.0.1:' + port + '?mode=listener&latency=120000&passphrase=' + secret + '&pbkeylen=16',
       '-map','0:v:0','-map','0:a:0','-c','copy','-t',String(length),file];
    const child = spawn(executable, args, {windowsHide: true, timeout: (length + 25) * 1000,
      stdio: ['ignore', ndi ? 'pipe' : 'ignore', 'ignore']});
    listeners.add(child);
    let text = '';
    child.stdout?.setEncoding('utf8').on('data', chunk => { text = (text + chunk).slice(-8192); });
    const listener = {slot, phase, length, file};
    listener.done = new Promise(resolve => {
      child.once('error', () => resolve(false));
      child.once('close', code => {
        listeners.delete(child);
        listener.ended = performance.now();
        if (ndi && code === 0) {
          try { listener.stats = JSON.parse(text.trim().split(/\r?\n/).at(-1)); }
          catch { resolve(false); return; }
        }
        resolve(code === 0);
      });
    });
    all.push(listener);
    return listener;
  }
  const launch = () => slots.forEach((slot, i) => receive(slot,
    cycle && i === 0 ? 10 : Math.ceil(seconds) + 10, 'initial'));
  if (!ndi) { launch(); await sleep(800); }
  const enabled = await send('set-feeds', ndi ? {mode} : {mode, srtHost: '127.0.0.1', srtBasePort: 20000,
    srtLatencyMs: 120, srtPassphrase: secret, srtSoftware});
  if (!check(enabled.ok, mode + ' enabled for concurrent capture')) throw new Error('Relay setup failed');
  if (ndi) {
    if (!await waitFor(() => slots.every(s => status(s)?.state === 'sending'), 15000, 'senders started'))
      throw new Error('NDI setup failed');
    launch();
  }
  if (!await waitFor(complete, 15000, 'all independent receivers connected')) throw new Error('Incomplete reception');
  check(complete(), 'receivers connected before the take');
  const start = feeds().map(f => ({...f}));
  if (!ndi) {
    // Every validator source is armed, so automatic SRT keeps the GPU for hardware ISOs (issue #14).
    const reserved = !srtSoftware && isoHardware;
    const cpu = srtSoftware || reserved;
    check(state().feeds.srtSoftware === srtSoftware && state().feeds.srtReservedForIsos === reserved &&
      start.length === slots.length &&
      start.every(f => cpu ? f.encoder === 'libx264' : ['nvenc','libx264'].includes(f.encoder)),
      'requested SRT path ' + (srtSoftware ? 'CPU' : reserved ? 'automatic, CPU to keep the GPU for ISOs' : 'automatic') +
      ', measured ' + start.map(f => f.encoder).join(', '));
  }
  let disrupted = false;
  let resumed = false;
  let sawInterruption = false;
  let unexpectedLoss = 0;
  let discardedAtReconnect;
  let priorDiscarded = start.find(f => f.slot === slots[0])?.discardedAudioFrames;
  return {
    async observe(remaining) {
      if (!state().recording?.active) return;
      if (cycle && !disrupted && all[0].ended) {
        disrupted = true;
        sawInterruption = await waitFor(() => !connected(status(slots[0])), 5000, 'receiver disconnect reported');
        await sleep(1000);
        receive(slots[0], Math.max(6, Math.ceil(remaining) + 5), 'return');
      }
      if (disrupted && !resumed && complete()) {
        resumed = true;
        discardedAtReconnect = status(slots[0]).discardedAudioFrames;
      }
      if (!disrupted && !ndi) priorDiscarded = status(slots[0])?.discardedAudioFrames;
      if (!slots.every((slot,i) => (cycle && i === 0 && !resumed) || connected(status(slot)))) ++unexpectedLoss;
    },
    async finish() {
      const stopped = performance.now();
      if (cycle) check(disrupted && sawInterruption && resumed, 'receiver disconnected and returned during capture');
      check(complete() && !unexpectedLoss, 'all receivers connected through record-stop, unexpected disconnect samples ' + unexpectedLoss);
      for (const initial of start) {
        const f = status(initial.slot);
        if (!ndi) {
          const disruptedSlot = cycle && initial.slot === slots[0];
          const discarded = f?.discardedAudioFrames - initial.discardedAudioFrames;
          const accounted = disruptedSlot && priorDiscarded === initial.discardedAudioFrames &&
            f?.discardedAudioFrames === discardedAtReconnect && discarded >= 0;
          check(Number.isSafeInteger(discarded) && (accounted || discarded === 0) &&
            (srtSoftware || !isoHardware ? f?.encoder === (srtSoftware ? 'libx264' : initial.encoder)
              : f?.encoder === 'libx264'),
            'S' + initial.slot + ' SRT ' + f?.encoder + ', discarded audio frames ' + discarded +
            (disruptedSlot ? ' including deliberate disconnect' : ''));
        }
        check(f && f.framesSent > initial.framesSent && f.audioSeconds > initial.audioSeconds &&
          f.framesSkipped === initial.framesSkipped,
          'S' + initial.slot + ' relay progressed, skipped frames ' + (f?.framesSkipped - initial.framesSkipped));
      }
      await Promise.all(all.map(l => l.done));
      for (const l of all) {
        const label = mode + ' S' + l.slot + ' ' + l.phase;
        if (!check(await l.done, label + ' received')) continue;
        if (!cycle || l.slot !== slots[0] || l.phase === 'return')
          check(l.ended >= stopped, label + ' stayed open through stop');
        if (ndi) {
          const m = l.stats;
          check(m?.ok && m.width === 1920 && m.height === 1080 && m.fps >= fps * 0.85 &&
            m.audioRate === 48000 && m.audioChannels === 2 && m.audioSeconds > l.length - 2 &&
            m.metadata && m.frames >= (l.length - 2) * fps * 0.85,
            label + ' 1080p, ' + m?.fps + ' fps, metadata, stereo ' + m?.audioSeconds + ' s');
        } else {
          const probe = existsSync(l.file) ? ffprobe(l.file) : null;
          const v = probe?.streams.find(s => s.codec_type === 'video');
          const a = probe?.streams.find(s => s.codec_type === 'audio');
          const duration = Number(probe?.format?.duration);
          check(v?.codec_name === 'h264' && v.width === 1920 && v.height === 1080 &&
            a?.codec_name === 'aac' && Number(a.sample_rate) === 48000 && a.channels === 2 &&
            duration >= l.length - 0.5, label + ' H.264, stereo AAC ' + duration.toFixed(2) + ' s');
          runTool('ffmpeg', ['-nostdin','-v','error','-xerror','-i',l.file,'-map','0:v:0','-map','0:a:0',
            '-f','null','-'], {timeout: Math.max(60000, l.length * 2000)});
        }
      }
      if (!ndi) check(state().feeds.srtEncrypted === true && !leaked(), 'SRT encryption on and secret absent from logs and state');
      const off = await send('set-feeds', {mode:'off'});
      check(off.ok && await waitFor(s => s.feeds?.mode === 'off' && !feeds().length, 10000, 'relay teardown'),
        'receivers and relay closed after recording');
    }
  };
}

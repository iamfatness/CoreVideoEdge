// Place a routine synthetic move halfway between two-second emissions.
// Keep the exact boundary available as a separate loss diagnostic.
export function roomMoveTime(seconds, explicitMs) {
  const value = explicitMs === undefined ? 7000 + Math.floor(seconds / 5) * 2000 : Number(explicitMs);
  if (!Number.isSafeInteger(value) || value < 1) throw Error('Invalid synthetic room move time');
  return value;
}

import { spawn } from 'node:child_process';
import { createInterface } from 'node:readline';

// A constant-rate slot keeps the latest input picture. Span a complete
// output period plus a guard picture so two arrivals rounded into the
// same slot cannot erase a one-picture flash. Still measure the leading edge.
export function flashPictures(inputRate, outputRate) {
  return outputRate ? Math.ceil(inputRate / outputRate) + 1 : 1;
}

export function flashDetector() {
  let bright = false;
  const times = [];
  return {times, observe(pts, luma) {
    if (!bright && luma >= 230) times.push(pts);
    bright = luma >= 230;
  }};
}

// Consume decoded samples and frame statistics as they arrive. Retain only
// slate times and counts. No raw media is included in the evidence report.
async function decode(file, args, timeout, consume) {
  const proc = spawn('ffmpeg', ['-nostdin', '-v', 'error', '-xerror', '-i', file, ...args],
    { windowsHide: true, timeout, stdio: ['ignore', 'pipe', 'ignore'] });
  const result = new Promise(resolve => {
    proc.once('error', () => resolve(false));
    proc.once('close', code => resolve(code === 0));
  });
  try {
    await consume(proc.stdout);
    if (!await result) throw new Error('Slate decoder failed or timed out');
  } finally {
    if (proc.exitCode === null && !proc.signalCode) proc.kill();
  }
}

export async function audioSlates(file, id, timeout) {
  const times = [];
  const packet = Buffer.alloc(960);
  let used = 0, samples = 0, last = -1e9, matched = 0, wrong = 0, firstWrong;
  const frequency = 220 + (id % 8) * 110;
  const coefficients = Array.from({length: 8}, (_, i) => 2 * Math.cos(2 * Math.PI * (220 + i * 110) / 48000));
  function inspect() {
    let peak = 0;
    for (let i = 0; i < 480; ++i) {
      const m = Math.abs(packet.readInt16LE(2 * i));
      peak = Math.max(peak, m);
      if (m > 24000 && samples + i - last > 4800) {
        last = samples + i;
        times.push(last / 48000);
      }
    }
    // Compare each 10 ms packet to all eight possible guest tones.
    // AAC padding, silence and slate bursts are not identity evidence.
    if (peak > 1800 && peak < 20000) {
      const power = coefficients.map(c => {
        let a = 0, b = 0;
        for (let i = 0; i < 960; i += 2) {
          const y = packet.readInt16LE(i) + c * a - b;
          b = a;
          a = y;
        }
        return a * a + b * b - c * a * b;
      });
      const best = Math.max(...power);
      if (best > 1e11) {
        if (power[id % 8] === best) ++matched;
        else if (power[id % 8] * 4 < best) {
          ++wrong;
          firstWrong ??= samples / 48000;
        }
      }
    }
    samples += 480;
  }
  await decode(file, ['-map', '0:a:0', '-ac', '1', '-ar', '48000', '-f', 's16le', '-'], timeout, async stream => {
    for await (const chunk of stream) {
      for (let i = 0; i < chunk.length;) {
        const n = chunk.copy(packet, used, i, i + packet.length - used);
        i += n;
        used += n;
        if (used === packet.length) { inspect(); used = 0; }
      }
    }
  });
  if (used) { packet.fill(0, used); inspect(); }
  return { times, frequency, matched, wrong, firstWrong };
}

export async function videoSlates(file, id, timeout) {
  const flashes = flashDetector();
  const expectedU = 90 + (id * 53) % 110;
  const expectedV = 90 + (id * 97) % 110;
  let pts, y, u, matched = 0, wrong = 0, firstWrong;
  await decode(file, ['-an', '-vf', 'scale=192:108,signalstats,metadata=print:file=-', '-f', 'null', '-'],
    timeout, async stream => {
      for await (const line of createInterface({input: stream, crlfDelay: Infinity})) {
        if (line.startsWith('frame:')) { pts = Number(line.split('pts_time:')[1]); y = u = undefined; }
        if (line.startsWith('lavfi.signalstats.YLOW=')) y = Number(line.split('=')[1]);
        if (line.startsWith('lavfi.signalstats.UAVG=')) u = Number(line.split('=')[1]);
        if (!line.startsWith('lavfi.signalstats.VAVG=')) continue;
        const v = Number(line.split('=')[1]);
        if (![pts, y, u, v].every(Number.isFinite)) throw new Error('Incomplete frame metadata');
        flashes.observe(pts, y);
        if (y < 24 && !matched) continue; // black before first video
        if (Math.abs(u - expectedU) <= 4 && Math.abs(v - expectedV) <= 4) ++matched;
        else { ++wrong; firstWrong ??= pts; }
      }
    });
  return { times: flashes.times, matched, wrong, firstWrong };
}

// The fake clock pauses while moving. Restart event numbering after a
// documented gap, never to excuse an isolated missing or duplicate flash.
export function compareSlates(tracks, duration, gaps = []) {
  const events = [];
  let missing = 0, extra = 0, maxSpread = 0;
  for (const track of tracks) {
    const a = track.audio;
    let j = 0;
    track.skews = [];
    track.missing = track.extra = 0;
    for (const t of track.video) {
      events.push({t, track});
      if (track.silent) continue;
      while (j < a.length && a[j] < t - 0.5) {
        if (a[j] > 0.05) ++track.extra;
        ++j;
      }
      if (j < a.length && Math.abs(a[j] - t) <= 0.5) track.skews.push((a[j++] - t) * 1000);
      else if (t > 0.05 && t < duration - 0.05) ++track.missing;
    }
    while (j < a.length) if (a[j++] < duration - 0.05) ++track.extra;
    missing += track.missing;
    extra += track.extra;
  }
  events.sort((a,b) => a.t - b.t);
  const groups = [];
  for (const {t, track} of events) {
    if (!groups.length || t - groups.at(-1).first > 0.5)
      groups.push({first: t, last: t, seen: new Set()});
    const g = groups.at(-1);
    if (g.seen.has(track)) ++extra;
    g.seen.add(track);
    g.last = t;
    maxSpread = Math.max(maxSpread, (g.last - g.first) * 1000);
  }
  let previous = 0;
  for (const g of [...groups, {first: duration}]) {
    if (g.seen) missing += tracks.length - g.seen.size;
    const interrupted = gaps.some(([start, end]) => start < g.first && end > previous);
    if (!interrupted) {
      const span = g.first - previous;
      if (span > 2.5) missing += Math.floor((span - 0.5) / 2);
      if (previous && g.seen && span < 1.5) ++extra;
    }
    previous = g.first;
  }
  return {count: groups.length, missing, extra, maxSpread};
}

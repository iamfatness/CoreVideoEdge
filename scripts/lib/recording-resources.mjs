import { spawn } from 'node:child_process';
import { createInterface } from 'node:readline';
import { appendFileSync } from 'node:fs';
import { join, parse } from 'node:path';

function median(rows) {
  const values = rows.slice().sort((a,b) => a - b);
  return (values[Math.floor((values.length - 1) / 2)] + values[Math.floor(values.length / 2)]) / 2;
}

export function growth(samples, start, end) {
  const warnings = [];
  const windows = [];
  const medians = [];
  for (let t = start + 600000; t + 600000 <= end; t += 600000)
    windows.push(samples.filter(s => s.utc >= t && s.utc < t + 600000));
  if (windows.length < 3) return {status:'untested', warnings, medians};
  // A show can end between ten-minute boundaries. Compare the actual
  // last ten minutes, without counting an overlapping tail as a new window.
  const last = end - 600000;
  const tail = samples.filter(s => s.utc >= last && s.utc < end);
  const pids = new Set([...windows.flat(), ...tail].flatMap(s => s.processes.map(p => p.pid)));
  for (const pid of pids) {
    const groups = windows.map(rows => rows.flatMap(s => s.processes.filter(p => p.pid === pid)));
    const finalGroup = tail.flatMap(s => s.processes.filter(p => p.pid === pid));
    if (finalGroup.length < 118 || groups.some(g => g.length < 118)) {
      warnings.push({pid, issue:'missing samples or process change'});
      continue;
    }
    const summary = {pid, role:groups[0][0].role, counts:groups.map(g => g.length),
      finalWindow:{start:last, samples:finalGroup.length}};
    medians.push(summary);
    for (const key of ['privateBytes', 'handles']) {
      if ([...groups, finalGroup].some(g => g.some(p => !Number.isSafeInteger(p[key]) || p[key] < 0))) {
        warnings.push({pid, key, issue:'invalid counter'});
        continue;
      }
      const values = groups.map(g => median(g.map(p => p[key])));
      summary[key] = values;
      const monotonic = values.some((v,i) => i > 1 && v > values[i-1] && values[i-1] > values[i-2]);
      const finalMedian = median(finalGroup.map(p => p[key]));
      summary.finalWindow[key] = finalMedian;
      if (Math.max(values.at(-1), finalMedian) > values[0] * 1.10 || monotonic)
        warnings.push({pid, key, values, finalMedian, monotonic});
    }
  }
  return {status: warnings.length || !pids.size ? 'review' : 'pass', warnings, medians};
}

export function monitor({node, outDir, here, check, state}) {
  const samples = [];
  const proc = spawn('pwsh', ['-NoLogo','-NoProfile','-NonInteractive','-File',join(here,'sample-recording.ps1'),
    '-Validator',String(process.pid),'-Node',String(node.pid),'-Volume',parse(outDir).root.slice(0,2)],
    {windowsHide:true, stdio:['ignore','pipe','pipe']});
  let failed = false;
  proc.stderr.resume();
  proc.on('error', () => { failed = true; });
  proc.on('exit', code => { if (code !== 0) failed = true; });
  createInterface({input:proc.stdout, crlfDelay:Infinity}).on('line', line => {
    try {
      const sample = JSON.parse(line);
      sample.writers = (state()?.recording?.streams ?? []).map(({slot, encoder, worstMs, writerHeartbeatMs,
        videoLost, videoDropped, audioLostPackets, encoderBacklogPeak}) =>
        ({slot, encoder, worstMs, writerHeartbeatMs, videoLost, videoDropped, audioLostPackets, encoderBacklogPeak}));
      appendFileSync(join(outDir,'resources.jsonl'), JSON.stringify(sample) + '\n');
      samples.push(sample);
    } catch { failed = true; }
  });
  return {
    last() { return samples.at(-1); },
    stop() { if (proc.exitCode === null) proc.kill(); },
    report(start, end, count) {
      const rows = samples.filter(s => s.utc >= start && s.utc <= end);
      const series = rows.flatMap(s => s.processes);
      const max = values => values.filter(Number.isFinite).reduce((a,v) => Math.max(a ?? 0,v), null);
      const peak = {diskWriteMs:max(rows.map(s => s.diskWriteMs)),
        systemGpuPct:max(rows.map(s => s.systemPeakEnginePct)), gpuPct:max(series.map(p => p.gpuPeakEnginePct)), cpuPct:max(series.map(p => p.cpuPct)),
        privateBytes:max(series.map(p => p.privateBytes)), handles:max(series.map(p => p.handles))};
      const coverage = rows.length >= Math.floor((end-start)/5000) - 1 &&
        rows.every((s,i) => s.gpuCounters > 0 && Number.isFinite(s.systemPeakEnginePct) && s.drivers.length && Number.isFinite(s.diskWriteMs) &&
          s.utc - (i ? rows[i-1].utc : start) < 7000 &&
          s.processes.some(p => p.pid === node.pid) &&
          s.processes.filter(p => p.role === 'corevideo-edge-iso').length === count) &&
        end - (rows.at(-1)?.utc ?? 0) < 7000;
      check(!failed && coverage && peak.cpuPct !== null && (peak.gpuPct !== null || rows.every(s => s.writers.length === count &&
          s.writers.every(w => w.encoder === 'software') && s.gpuCounters > 0)),
        rows.length + ' five-second resource samples, peak process CPU ' + peak.cpuPct + '%, GPU ' +
        (peak.gpuPct == null ? 'no attributed engine, system peak ' + peak.systemGpuPct?.toFixed(1) + '%' : peak.gpuPct.toFixed(1) + '%') + ', private bytes ' + peak.privateBytes + ', handles ' + peak.handles +
        ', drive write ' + peak.diskWriteMs?.toFixed(2) + ' ms');
      const trend = growth(rows, start, end);
      if (end - start >= 2400000) check(trend.status === 'pass', 'resource growth ' + trend.status);
      return {start, end, peak, samples:rows.length, drivers:rows[0]?.drivers, trend};
    }
  };
}

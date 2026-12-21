import {readFileSync, statSync, writeFileSync} from 'node:fs';
import {evaluatePairedSlates} from './lib/paired-slates.mjs';

try {
  const [, , input, output] = process.argv;
  if (process.argv.length !== 4 || !output.endsWith('.json')) throw Error();
  const file = statSync(input);
  if (!file.isFile() || file.size > 65536) throw Error();
  const report = evaluatePairedSlates(JSON.parse(readFileSync(input, 'utf8').replace(/^\uFEFF/, '')));
  writeFileSync(output, JSON.stringify(report, null, 2) + '\n', {flag:'wx'});
  console.log(report.scope);
  if (report.withinLimits) console.log('All entered measurements are within the supplied limits.');
  else {
    console.error('Outside limits', report.failures.join(', '));
    process.exitCode = 1;
  }
} catch {
  // Parsing errors and OS exceptions may include local paths or parts of private input.
  console.error('Use node scripts/compare-slates.mjs input.json new-report.json with a complete slate worksheet and unused output.');
  process.exitCode = 2;
}

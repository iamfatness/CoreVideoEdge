// All times are operator-observed media timeline offsets, never host clocks.
const marks = ['start', 'middle', 'end'];
const recorders = ['edge', 'pro'];
const tracks = ['videoUs', 'audioUs'];

function exact(row, keys) {
  if (!row || typeof row !== 'object' || Array.isArray(row) ||
      Object.keys(row).length !== keys.length || keys.some(k => !Object.hasOwn(row, k)))
    throw Error('Expected exactly ' + keys.join(', '));
}

function validTime(t) {
  return Number.isSafeInteger(t) && t >= 0 && t <= 7 * 86400 * 1000000;
}

export function evaluatePairedSlates(input) {
  exact(input, ['schemaVersion','expectedSlots','limits','pairs']);
  const {expectedSlots, limits, pairs} = input;
  if (input.schemaVersion !== 1 || !Array.isArray(expectedSlots) ||
      expectedSlots.length < 1 || expectedSlots.length > 8 ||
      expectedSlots.some(s => !Number.isInteger(s) || s < 1 || s > 8) ||
      new Set(expectedSlots).size !== expectedSlots.length ||
      !Array.isArray(pairs) || pairs.length !== expectedSlots.length)
    throw Error('Expected one Edge/Pro pair per planned slot.');
  exact(limits, ['avUs','cameraUs','driftUs']);
  if (!Object.values(limits).every(validTime)) throw Error('Supply agreed limits in whole microseconds.');
  const failures = [];
  function check(value, limit, label) {
    if (Math.abs(value) > limit) failures.push(label);
    return value;
  }
  const results = expectedSlots.map(slot => {
    const pair = pairs.find(row => row?.slot === slot);
    exact(pair, ['slot', ...recorders]);
    for (const side of recorders) {
      exact(pair[side], marks);
      for (const [i, mark] of marks.entries()) {
        const at = pair[side][mark];
        exact(at, tracks);
        if (!tracks.every(k => validTime(at[k]) && (!i || at[k] > pair[side][marks[i-1]][k])))
          throw Error('Expected increasing media times for every track.');
      }
    }
    const observations = {};
    for (const mark of marks) {
      const {edge, pro} = pair;
      const label = 'S' + slot + ' ' + mark;
      const row = {
        edgeAvUs:check(edge[mark].audioUs - edge[mark].videoUs, limits.avUs, label + ' Edge A/V'),
        proAvUs:check(pro[mark].audioUs - pro[mark].videoUs, limits.avUs, label + ' Pro A/V'),
        videoOffsetUs:pro[mark].videoUs - edge[mark].videoUs,
        audioOffsetUs:pro[mark].audioUs - edge[mark].audioUs,
      };
      const baseline = observations.start ?? row;
      for (const [field, name] of [['videoOffsetUs','video'], ['audioOffsetUs','audio'],
                                  ['edgeAvUs','edgeAv'], ['proAvUs','proAv']])
        row[name + 'DriftUs'] = check(row[field] - baseline[field], limits.driftUs, label + ' ' + name + ' drift');
      observations[mark] = row;
    }
    return {slot, observations};
  });
  const cameraSpreadUs = {};
  for (const mark of marks) {
    cameraSpreadUs[mark] = {};
    for (const side of recorders) {
      const times = pairs.map(p => p[side][mark].videoUs);
      cameraSpreadUs[mark][side] = check(Math.max(...times) - Math.min(...times),
        limits.cameraUs, side + ' ' + mark + ' camera spread');
    }
  }
  return {schemaVersion:1, limits, pairs:results, cameraSpreadUs, failures,
    withinLimits:failures.length === 0, scope:'Entered measurements only. Live qualification requires independent review.'};
}

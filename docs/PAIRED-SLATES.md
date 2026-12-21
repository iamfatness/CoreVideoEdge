# Edge and Pro slate worksheet

Use a single flash and clap visible and audible to all expected receivers near the start, middle and end. Record the exact show duration, candidate build, profile, independent backup source and operator observations in the private run log. Agree on tolerances before recording. The figures below are an artificial arithmetic example.

1. Import the original files into the agreed editor. Keep each recorder’s timeline intact. Disable automatic sync, retiming and silence removal. All Edge sources must share one time origin and all Pro sources another. Preserve each file’s start relative to its recorder. If a recorder cannot provide that reference, record the camera spread as unavailable and leave the gate open.
2. On each timeline locate the first bright frame and matching clap onset for each mark. Use presentation time in whole microseconds. Record frame rate, time resolution and uncertainty privately. Use the same conventions for both devices. Do not compare machine clocks or normalize each file to its first flash.
3. Make a private JSON worksheet outside the repository. List the planned slots, including every receiver required for backup. Include one pair per slot. Use only slot numbers. If a mark is missing, ambiguous or inaudible, record the failure and investigate. Do not enter a guessed time.

```json
{
  "schemaVersion": 1,
  "expectedSlots": [1],
  "limits": {"avUs": 4000, "cameraUs": 2000, "driftUs": 1000},
  "pairs": [{
    "slot": 1,
    "edge": {
      "start":  {"videoUs": 1000000, "audioUs": 1000500},
      "middle": {"videoUs": 5000000, "audioUs": 5000500},
      "end":    {"videoUs": 9000000, "audioUs": 9000500}
    },
    "pro": {
      "start":  {"videoUs": 1900000, "audioUs": 1900500},
      "middle": {"videoUs": 5900100, "audioUs": 5900500},
      "end":    {"videoUs": 9900200, "audioUs": 9900600}
    }
  }]
}
```

Run `node scripts/compare-slates.mjs input.json new-report.json` with private file paths. An existing output is never overwritten. Exit 0 means the entered measurements met the supplied limits, 1 means at least one exceeded a limit and 2 means the comparison could not run.

A positive A/V value means audio followed video. A positive offset means the mark occurred later on the Pro timeline. For the example the initial video offset is 900,000 µs and the final video drift is +200 µs. Drift is the change since the first mark, checked at both subsequent marks for each track and for A/V on both machines. Camera spread is the range across slots for each recorder and mark. A single slot cannot establish multicamera performance.

Review the report alongside decode results, actual slate order, gaps, identity and monitor notes, file hashes and independent backup playback. The calculation cannot confirm that the data came from a real show, that all planned slots were entered, or that the footage is suitable for delivery. Never attach the private worksheet or report to a release.

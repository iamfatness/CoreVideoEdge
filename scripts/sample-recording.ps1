# Local synthetic QA only. Never collect command lines, paths, hostnames or meeting details.
[CmdletBinding()]
param(
  [Parameter(Mandatory)][int] $Validator,
  [Parameter(Mandatory)][int] $Node,
  [Parameter(Mandatory)][string] $Volume
)
$ErrorActionPreference = 'Stop'
$clock = [Diagnostics.Stopwatch]::StartNew()
$logical = [Environment]::ProcessorCount
$gpu = [Diagnostics.PerformanceCounterCategory]::new('GPU Engine')
$disk = [Diagnostics.PerformanceCounter]::new('LogicalDisk', 'Avg. Disk sec/Write', $Volume)
$null = $disk.NextValue()
$before = $gpu.ReadCategory()['Utilization Percentage']
$prior = @{}
$due = $clock.ElapsedMilliseconds
$owner = Get-Process -Id $Node
$drivers = @(Get-CimInstance Win32_VideoController | ForEach-Object { $_.DriverVersion })
while (!$owner.HasExited) {
  $due += 5000
  $now = $clock.ElapsedMilliseconds
  $tree = @(Get-CimInstance -Query 'SELECT ProcessId, ParentProcessId, Name FROM Win32_Process' |
    Where-Object Name -Match '^(corevideo-edge(-iso(-lab)?|-stall-lab|-ndi-probe)?|corevideo-zoom-engine(-fake)?|ffmpeg)\.exe$')
  $parents = @{$Validator=$true}
  foreach ($pass in 1..4) {
    foreach ($entry in $tree) {
      if ($parents[[int]$entry.ParentProcessId]) { $parents[[int]$entry.ProcessId] = $true }
    }
  }
  $after = $gpu.ReadCategory()['Utilization Percentage']
  $util = @{}
  $systemPeak = $null
  foreach ($key in $after.Keys) {
    if ($key -notmatch '^pid_(\d+)_') { continue }
    $procId = [int]$Matches[1]
    if (!$before.Contains($key)) { continue }
    $value = [Diagnostics.CounterSample]::Calculate($before[$key].Sample,$after[$key].Sample)
    $systemPeak = [Math]::Max([double]$systemPeak, [double]$value)
    if (!$parents[$procId]) { continue }
    $util[$procId] = [Math]::Max([double]$util[$procId], [double]$value)
  }
  $before = $after
  $measured = @{}
  $rows = foreach ($entry in $tree) {
    $procId = [int]$entry.ProcessId
    if (!$parents[$procId]) { continue }
    $p = Get-Process -Id $procId -ErrorAction SilentlyContinue
    if (!$p) { continue }
    try {
      $identity = "$procId-" + $p.StartTime.Ticks
      $used = $p.TotalProcessorTime.TotalMilliseconds
      $cpu = if ($prior.ContainsKey($identity)) {
        [Math]::Round(($used - $prior[$identity].used) * 100 / ($now - $prior[$identity].at) / $logical,3)
      }
      $measured[$identity] = @{used=$used; at=$now}
      [ordered]@{ role=$p.ProcessName; pid=$procId; privateBytes=$p.PrivateMemorySize64; handles=$p.HandleCount; threads=$p.Threads.Count
        cpuPct=$cpu; gpuPeakEnginePct=$util[$procId] }
    } catch { if (!$p.HasExited) { throw } }
  }
  $prior = $measured
  [ordered]@{ utc=[DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds(); processes=@($rows)
    systemPeakEnginePct=$systemPeak; diskWriteMs=1000*$disk.NextValue(); gpuCounters=$after.Count; drivers=$drivers; logicalProcessors=$logical
  } | ConvertTo-Json -Depth 5 -Compress
  $wait = $due - $clock.ElapsedMilliseconds
  if ($wait -gt 0 -and $owner.WaitForExit([int]$wait)) { break }
}
$disk.Dispose()

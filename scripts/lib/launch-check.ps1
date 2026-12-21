function Test-EdgeLaunch([string]$dir, [string]$label, [string]$repo, [string]$out) {
  Write-Host "gates on the $label copy"
  $node = Join-Path $dir 'corevideo-edge.exe'

  $v = & $node --version
  if ($LASTEXITCODE -ne 0 -or "$v" -notmatch '^corevideo-edge ') { throw "$label node --version failed: $v" }
  Write-Host "  node: $v"

  # The node + fake engine answer a state request, then quit on stdin EOF.
  $psi = New-Object System.Diagnostics.ProcessStartInfo
  $psi.FileName = $node
  $psi.Arguments = '--fake'
  $psi.WorkingDirectory = $dir
  $psi.UseShellExecute = $false
  $psi.EnvironmentVariables['LOCALAPPDATA'] = Join-Path $out 'synthetic-profile'
  $psi.RedirectStandardInput = $true
  $psi.RedirectStandardOutput = $true
  $psi.RedirectStandardError = $true
  $psi.CreateNoWindow = $true
  $p = [System.Diagnostics.Process]::Start($psi)
  $null = $p.StandardError.BaseStream.CopyToAsync([IO.Stream]::Null)
  $p.StandardInput.WriteLine('{"cmd":"state","id":"gate"}')
  $p.StandardInput.Flush()
  $sawState = $false; $sawEngine = $false
  $deadline = (Get-Date).AddSeconds(20)
  while ((Get-Date) -lt $deadline -and -not ($sawState -and $sawEngine)) {
    $readTask = $p.StandardOutput.ReadLineAsync()
    if (-not $readTask.Wait(5000)) { break }
    $line = $readTask.Result
    if ($null -eq $line) { break }
    if ($line -match '"type"\s*:\s*"state"') {
      $sawState = $true
      if ($line -match '"engineKind"\s*:\s*"fake"') { $sawEngine = $true }
    }
  }
  $p.StandardInput.Close()
  if (-not $p.WaitForExit(15000)) { $p.Kill(); throw "$label node did not quit on stdin EOF" }
  if ($p.ExitCode -ne 0) { throw 'Node exited with an error.' }
  if (-not $sawState) { throw "$label node sent no state line." }
  if (-not $sawEngine) { throw "$label node never reported the fake engine." }
  Write-Host "  node + fake engine: state OK, clean exit ($($p.ExitCode))"

  # The self-contained app starts and renders a real screen without a window.
  $png = Join-Path $out "gate-$label-routing.png"
  $fixture = Join-Path $repo 'docs\screenshots\fixtures\state-in-meeting.json'
  $app = Start-Process -FilePath (Join-Path $dir 'CoreVideoEdge.exe') -ArgumentList @('--screenshot', "`"$fixture`"", 'routing', "`"$png`"") `
    -WorkingDirectory $dir -PassThru -WindowStyle Hidden
  if (!$app.WaitForExit(30000)) { $app.Kill(); throw "Headless render timed out." }
  if ($app.ExitCode -ne 0 -or -not (Test-Path $png) -or (Get-Item $png).Length -lt 10000) {
    throw "$label app could not render the Routing screen (exit $($app.ExitCode))"
  }
  Write-Host "  app: rendered Routing headlessly ($([math]::Round((Get-Item $png).Length / 1KB)) KB)"
}

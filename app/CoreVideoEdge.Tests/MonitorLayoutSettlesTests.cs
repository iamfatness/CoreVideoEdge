using System.Diagnostics;
using Xunit;

namespace CoreVideoEdge.Tests;

// Live crash 2026-11-27: Monitor with 8 routed guests killed the app with
// Avalonia's "Infinite layout loop detected". FitTiles inferred the status
// strip's height from the tile's rounded height minus a computed picture
// height, so the estimate moved with the tile width (440 -> 441 -> 440 ...).
// Renders the real window headless (the app's --screenshot mode, its own
// process: Avalonia initialises once per process) at sizes that looped.
public sealed class MonitorLayoutSettlesTests
{
    [Theory]
    [InlineData(1357, 1000)]
    [InlineData(1400, 1000)]
    [InlineData(1771, 1000)]
    [InlineData(1280, 800)]
    [InlineData(1920, 1080)]
    public async Task MonitorWithEightTilesSettles(int width, int height)
    {
        var exe = Path.Combine(AppContext.BaseDirectory, "CoreVideoEdge.exe");
        var state = Path.Combine(AppContext.BaseDirectory, "Fixtures", "state-in-meeting.json");
        var output = Path.Combine(Path.GetTempPath(), $"cve-monitor-settles-{Guid.NewGuid():N}.png");
        var start = new ProcessStartInfo(exe)
        {
            RedirectStandardError = true,
            RedirectStandardOutput = true,
            UseShellExecute = false,
        };
        foreach (var arg in new[] { "--screenshot", state, "monitor", output, "--signed-in", "--size", $"{width}x{height}" })
            start.ArgumentList.Add(arg);
        try
        {
            using var process = Process.Start(start)!;
            var stderr = process.StandardError.ReadToEndAsync();
            _ = process.StandardOutput.ReadToEndAsync();
            Assert.True(process.WaitForExit(60_000), "screenshot render hung");
            Assert.True(process.ExitCode == 0, $"exit {process.ExitCode}: {await stderr}");
        }
        finally
        {
            File.Delete(output);
        }
    }
}

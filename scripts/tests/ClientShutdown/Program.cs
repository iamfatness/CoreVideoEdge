using CoreVideoEdge;
using System.Diagnostics;
using System.Security.Cryptography;

// Run from repository root. Only the isolated, fake-only build can be started.
var exe = Path.GetFullPath("build/isolated-lab/bin/corevideo-edge-stall-lab.exe");
var root = Directory.CreateTempSubdirectory("edge-close-").FullName;
var config = Path.Combine(root, "config.json");
File.WriteAllText(config, "{}");
Environment.SetEnvironmentVariable("LOCALAPPDATA", Path.Combine(root, "profile"));
Environment.SetEnvironmentVariable("COREVIDEO_FAKE_ENGINE_PARTICIPANTS", "3");
Environment.SetEnvironmentVariable("COREVIDEO_FAKE_NO_CHURN", "1");
Environment.SetEnvironmentVariable("EDGE_LAB_LONG", "1");
await Run(false);
await Run(true);

async Task Run(bool force)
{
    var folder = Directory.CreateDirectory(Path.Combine(root, force ? "forced" : "normal")).FullName;
    Environment.SetEnvironmentVariable("EDGE_LAB_STALL", force ? "finalize" : null);
    var client = new EdgeNodeClient(Path.Combine(folder, "client.log"));
    client.Start(exe, config, fakeEngine: true);
    Task? close = null;
    async Task WaitFor(Func<EdgeState, bool> satisfied)
    {
        using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(25));
        while (client.Current is not { } s || !satisfied(s)) await Task.Delay(50, deadline.Token);
    }
    async Task Send(string cmd, object fields)
    {
        var reply = await client.SendAsync(cmd, fields).WaitAsync(TimeSpan.FromSeconds(35));
        if (!reply.Ok) throw new Exception("Command failed in shutdown lab: " + cmd);
    }
    try
    {
        if (client.EmergencyExit()) throw new Exception("Emergency exit enabled outside shutdown");
        await WaitFor(s => s.Phase == "idle");
        await Send("join", new { meeting = "https://zoom.us/j/1234567890?pwd=fake" });
        await WaitFor(s => s.InMeeting && s.Participants?.Count(p => !p.Self && p.VideoOn) >= 2);
        foreach (var p in client.Current!.Participants!.Where(p => !p.Self && p.VideoOn).Take(2))
            await Send("subscribe", new { participantId = p.Id, on = true });
        await Send("set-record-folder", new { path = folder });
        await WaitFor(s => s.Participants?.Count(p => p.Receiving) == 2);
        await Send("record-start", new { });
        await WaitFor(s => s.Recording && s.Streams.Count == 2 && s.RecordingElapsedMs >= 4000);
        var take = client.Current!;
        var watch = Stopwatch.StartNew();
        close = client.DisposeAsync().AsTask();
        if (force)
        {
            await WaitFor(s => s.RecordingPhase == "stopping" && s.Streams.Any(h => h.State == "finalized"));
            await Task.Delay(5100);
            if (close.IsCompleted || !client.EmergencyExit()) throw new Exception("Expected blocked shutdown");
        }
        await close.WaitAsync(TimeSpan.FromSeconds(30));
        if (!force)
        {
            if (client.Current!.RecordingPhase != "closed" || client.Current.Streams.Any(h => h.State != "finalized"))
                throw new Exception("Normal shutdown lacked confirmation");
            Console.WriteLine($"Normal close confirmed both writers in {watch.ElapsedMilliseconds} ms.");
            return;
        }
        if (client.Current!.RecordingPhase == "closed") throw new Exception("Forced close claimed success");
        var files = Directory.GetFiles(take.SessionDir!).Order().ToArray();
        if (files.Count(p => p.EndsWith(".mp4")) != 2) throw new Exception("Missing interrupted files");
        string[] Hashes() => files.Select(p =>
        {
            using var stream = File.OpenRead(p);
            return Convert.ToHexString(SHA256.HashData(stream));
        }).ToArray();
        // Process exit does not guarantee that every writer handle has closed.
        // Refuse a still-owned file and require release within a bounded interval.
        var release = Stopwatch.StartNew();
        string[] before;
        for (;;)
        {
            try { before = Hashes(); break; }
            catch (IOException ex) when ((ex.HResult & 0xffff) is 32 or 33 && release.ElapsedMilliseconds < 10000)
            {
                await Task.Delay(50);
            }
        }
        Console.WriteLine($"Original hashes available after {release.ElapsedMilliseconds} ms.");
        for (int pass = 0; pass < 2; pass++)
        {
            await using var reader = new EdgeNodeClient(Path.Combine(folder, "scan.log"));
            reader.Start(exe, config, fakeEngine: true);
            var result = await reader.SendAsync("list-recovery", new { root = folder }).WaitAsync(TimeSpan.FromSeconds(15));
            if (!result.Ok || result.Recovery?.Takes.SingleOrDefault() is not { Status: "incomplete" } row
                || row.TakeId != take.TakeId || !before.SequenceEqual(Hashes()))
                throw new Exception("Incomplete take was missing or modified");
        }
        Console.WriteLine("Emergency close left the take incomplete. Two restarts preserved every original hash.");
    }
    finally
    {
        close ??= client.DisposeAsync().AsTask();
        await close.WaitAsync(TimeSpan.FromSeconds(70));
    }
}

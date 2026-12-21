using System.Collections.Concurrent;
using System.Text;
using Xunit;

namespace CoreVideoEdge.Tests;

public class NodeInputTests
{
    private sealed class SlowPipe : TextWriter
    {
        public override Encoding Encoding => Encoding.UTF8;
        public readonly ManualResetEventSlim Blocked = new();
        public readonly ManualResetEventSlim Release = new();
        public readonly ConcurrentQueue<string> Lines = new();
        public override void WriteLine(string? line)
        {
            Blocked.Set();
            if (!Release.Wait(5000)) throw new IOException();
            Lines.Enqueue(line!);
        }
    }

    [Fact]
    public async Task FullPipeDoesNotBlockCloseOrDeliverQueuedStart()
    {
        var pipe = new SlowPipe();
        var failed = new ConcurrentQueue<string>();
        var input = new NodeInput(pipe, (id, _) => failed.Enqueue(id));
        Assert.True(input.Post("1", "state", false, false));
        Assert.True(pipe.Blocked.Wait(2000));
        Assert.True(input.Post("2", "start", false, false));
        var close = input.CloseAsync();
        Assert.False(close.IsCompleted);
        Assert.False(input.Post("3", "later", false, false));
        pipe.Release.Set();
        await close.WaitAsync(TimeSpan.FromSeconds(2));
        Assert.Equal(["2"], failed.ToArray());
        Assert.Equal(["state", """{"cmd":"quit"}"""], pipe.Lines.ToArray());
    }

    [Fact]
    public async Task ExpiredKeyAndStartAreSkippedButReleaseSurvives()
    {
        var pipe = new SlowPipe();
        long now = 0;
        var failed = new ConcurrentQueue<string>();
        var input = new NodeInput(pipe, (id, _) => failed.Enqueue(id), () => now);
        Assert.True(input.Post("1", "state", false, false));
        Assert.True(pipe.Blocked.Wait(2000));
        Assert.True(input.Post("2", "key", false, true));
        Assert.True(input.Post("3", "start", false, false));
        Assert.True(input.Post("4", "release", true, false));
        now = 1200;
        pipe.Release.Set();
        Assert.True(SpinWait.SpinUntil(() => pipe.Lines.Count >= 2, 2000));
        await input.CloseAsync();
        Assert.Equal(["2", "3"], failed.ToArray());
        Assert.Equal(["state", "release", """{"cmd":"quit"}"""], pipe.Lines.ToArray());
    }

    [Fact]
    public async Task ReleaseAtCapacityClearsHeldKeysLatchesAndTone()
    {
        var pipe = new SlowPipe();
        var failed = new ConcurrentQueue<string>();
        var input = new NodeInput(pipe, (id, _) => failed.Enqueue(id));
        Assert.True(input.Post("1", "state", false, false));
        Assert.True(pipe.Blocked.Wait(2000));
        for (int i = 0; i < NodeInput.Capacity; i++)
            Assert.True(input.Post(i.ToString(), "key", false, true));
        Assert.False(input.Post("extra", "key", false, true));
        Assert.True(input.Post("stop", "stop", false, false, stop: true));
        Assert.False(input.Post("extra", "key", false, true));
        Assert.False(input.Post("off", "release", true, false));
        pipe.Release.Set();
        Assert.True(SpinWait.SpinUntil(() => pipe.Lines.Count >= 5, 2000));
        await input.CloseAsync();
        Assert.Equal(NodeInput.Capacity, failed.Count);
        Assert.Equal(["state", """{"cmd":"comms-latch","all":true,"on":false}""",
            """{"cmd":"comms-release-all"}""", """{"cmd":"comms-tone","on":false}""",
            "stop", """{"cmd":"quit"}"""], pipe.Lines.ToArray());
    }
}

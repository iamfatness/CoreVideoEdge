namespace CoreVideoEdge;

// A full OS pipe must never block the UI (including the emergency exit dialog).
// The single writer owns stdin. Preserve FIFO order while the link is healthy.
internal sealed class NodeInput
{
    internal const int Capacity = 64;
    private readonly Queue<Entry> _queue = new();
    private readonly Action<string, string> _fail;
    private readonly Func<long> _now;
    private bool _closing, _silence;
    private readonly Task _worker;
    private sealed record Entry(string Id, string Line, long Expires, bool Stop);

    internal NodeInput(TextWriter stdin, Action<string, string> fail, Func<long>? now = null)
    {
        _fail = fail;
        _now = now ?? (() => Environment.TickCount64);
        _worker = Task.Factory.StartNew(() => Write(stdin), CancellationToken.None,
            TaskCreationOptions.LongRunning, TaskScheduler.Default);
    }

    internal bool Post(string id, string line, bool release, bool transmit, bool stop = false)
    {
        lock (_queue)
        {
            if (_closing) return false;
            if (_queue.Count >= Capacity && (!stop || _queue.Count > Capacity))
            {
                // Even if the queue is full, a release must reach the engine.
                // Cancel older pending commands so they cannot key the mic again.
                if (release)
                {
                    CancelPending(keepStop: true);
                    _silence = true;
                    Monitor.Pulse(_queue);
                }
                return false;
            }
            // Never replay a stale key-down or execute an old start after a stall.
            // One additional slot is reserved for stop. A take-scoped stop
            // remains safe if the writer wakes after the usual command window.
            _queue.Enqueue(new(id, line, release || stop ? long.MaxValue : _now() + (transmit ? 250 : 1000), stop));
            Monitor.Pulse(_queue);
            return true;
        }
    }

    internal Task CloseAsync()
    {
        lock (_queue)
        {
            _closing = true;
            CancelPending();
            Monitor.Pulse(_queue);
        }
        return _worker;
    }

    private void CancelPending(bool keepStop = false)
    {
        for (int left = _queue.Count; left > 0; --left)
        {
            var entry = _queue.Dequeue();
            if (keepStop && entry.Stop) _queue.Enqueue(entry);
            else _fail(entry.Id, "Node command cancelled before delivery.");
        }
    }

    private void Write(TextWriter stdin)
    {
        Entry? current = null;
        try
        {
            for (;;)
            {
                lock (_queue)
                {
                    while (!_closing && !_silence && _queue.Count == 0) Monitor.Wait(_queue);
                    if (_closing) break;
                    current = _silence ? null : _queue.Dequeue();
                    _silence = false;
                }
                if (current is null)
                {
                    stdin.WriteLine("""{"cmd":"comms-latch","all":true,"on":false}""");
                    stdin.WriteLine("""{"cmd":"comms-release-all"}""");
                    stdin.WriteLine("""{"cmd":"comms-tone","on":false}""");
                }
                else if (_now() >= current.Expires) _fail(current.Id, "Node busy. Command expired before delivery.");
                else stdin.WriteLine(current.Line);
                current = null;
            }
            stdin.WriteLine("""{"cmd":"quit"}""");
        }
        catch (Exception ex) when (ex is IOException or InvalidOperationException)
        {
            if (current is not null) _fail(current.Id, "Node input failed. Status unknown.");
        }
        finally
        {
            lock (_queue)
            {
                _closing = true;
                CancelPending();
            }
            try { stdin.Close(); }
            catch (Exception ex) when (ex is IOException or InvalidOperationException) { }
        }
    }
}

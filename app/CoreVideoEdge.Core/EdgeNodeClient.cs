using System.Collections.Concurrent;
using System.Diagnostics;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreVideoEdge;

public sealed record RecoveryTake(string Directory, string Status, string? TakeId, string[]? Files,
    long? LastEventMs, string? Warning, bool TemporaryManifest)
{
    public override string ToString() => $"{Status} · {Path.GetFileName(Directory)}";
}

public sealed record RecoveryListing(RecoveryTake[] Takes, int SkippedLocked, int Rejected, bool Truncated);

public sealed record EdgeCommandResult(bool Ok, string? Error, RecoveryListing? Recovery = null, string? JobId = null, long? ElapsedMs = null);

// Runs corevideo-edge.exe as a child process and speaks its JSON-line control
// API (docs/PROTOCOL.md). The node owns all real work; this class only
// forwards operator commands and surfaces the node's state.
public sealed class EdgeNodeClient : IAsyncDisposable
{
    private readonly ConcurrentDictionary<string, TaskCompletionSource<EdgeCommandResult>> _pending = new();
    private NodeInput? _input;
    private readonly string _logPath;
    private Process? _process;
    private StreamWriter? _log;
    private int _nextId;
    private Task? _stdout, _stderr;
    private volatile bool _closing;
    private readonly object _logLock = new();

    private void Log(string line)
    {
        try { lock (_logLock) _log?.WriteLine(line); }
        catch (IOException) { } // diagnostic volume failure must not stop draining the pipes
    }

    public EdgeNodeClient(string logPath) => _logPath = logPath;

    public event Action<EdgeState>? StateChanged;
    public event Action<string>? Exited;

    public EdgeState? Current { get; private set; }

    // `--fake` uses the synthetic meeting engine (COREVIDEO_EDGE_FAKE=1 or a
    // command-line flag on the app); otherwise the real Zoom engine beside it.
    public void Start(string nodeExecutable, string configPath, bool fakeEngine)
    {
        if (!File.Exists(nodeExecutable))
            throw new FileNotFoundException($"corevideo-edge.exe not found at {nodeExecutable}.");
        Directory.CreateDirectory(Path.GetDirectoryName(_logPath)!);
        RotateLog();
        _log = new StreamWriter(new FileStream(_logPath, FileMode.Append, FileAccess.Write, FileShare.ReadWrite), new UTF8Encoding(false))
        {
            AutoFlush = true,
        };
        var start = new ProcessStartInfo(nodeExecutable)
        {
            UseShellExecute = false,
            RedirectStandardInput = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            CreateNoWindow = true,
            StandardInputEncoding = new UTF8Encoding(false),
            StandardOutputEncoding = new UTF8Encoding(false),
            StandardErrorEncoding = new UTF8Encoding(false),
            WorkingDirectory = Path.GetDirectoryName(nodeExecutable)!,
        };
        start.ArgumentList.Add("--config");
        start.ArgumentList.Add(configPath);
        if (fakeEngine) start.ArgumentList.Add("--fake");
        _process = Process.Start(start) ?? throw new InvalidOperationException("Could not start corevideo-edge.exe.");
        _process.StandardInput.AutoFlush = true;
        _log.WriteLine($"--- {DateTime.Now:O} started {nodeExecutable} (fake={fakeEngine}) pid {_process.Id}");
        var process = _process;
        _input = new NodeInput(process.StandardInput, (id, error) =>
        {
            if (_pending.TryRemove(id, out var pending)) pending.TrySetResult(new(false, error));
        });
        _stdout = Task.Run(() => ReadStdout(process));
        _stderr = Task.Run(() => ReadStderr(process));
    }

    public Task<EdgeCommandResult> SendAsync(string cmd, object? fields = null)
    {
        var process = _process;
        if (_closing || process is null || process.HasExited)
            return Task.FromResult(new EdgeCommandResult(false, "The Edge node is not running."));
        var id = Interlocked.Increment(ref _nextId).ToString();
        var node = fields is null ? new JsonObject() : JsonSerializer.SerializeToNode(fields)!.AsObject();
        node["cmd"] = cmd;
        node["id"] = id;
        var line = node.ToJsonString();
        if (Encoding.UTF8.GetByteCount(line) > 65535)
            return Task.FromResult(new EdgeCommandResult(false, "Command exceeds the node input limit."));
        bool key = cmd is "comms-key" or "comms-latch" or "comms-tone";
        bool transmit = key && node["on"] is JsonValue value && value.TryGetValue<bool>(out var on) && on;
        bool release = cmd == "comms-release-all" || (key && !transmit);
        var tcs = new TaskCompletionSource<EdgeCommandResult>(TaskCreationOptions.RunContinuationsAsynchronously);
        _pending[id] = tcs;
        bool stop = cmd == "record-stop" && node["expectedTakeId"] is not null;
        if (_input?.Post(id, line, release, transmit, stop) != true)
        {
            _pending.TryRemove(id, out _);
            return Task.FromResult(new EdgeCommandResult(false, "Node input unavailable. Check the current state."));
        }
        // Commands are answered within the node's loop; record-stop finalizes
        // files (bounded) and join starts the engine, so allow generous time.
        return AwaitReply(id, cmd, tcs.Task);
    }

    private async Task<EdgeCommandResult> AwaitReply(string id, string cmd, Task<EdgeCommandResult> task)
    {
        try { return await task.WaitAsync(TimeSpan.FromSeconds(90)).ConfigureAwait(false); }
        catch (TimeoutException)
        {
            _pending.TryRemove(id, out _);
            return new(false, $"No answer from the Edge node to '{cmd}'. Status unknown.");
        }
    }

    private void ReadStdout(Process process)
    {
        try
        {
            string? line;
            while ((line = process.StandardOutput.ReadLine()) is not null)
            {
                if (line.Length == 0) continue;
                try
                {
                    using var doc = JsonDocument.Parse(line);
                    var root = doc.RootElement;
                    var type = root.TryGetProperty("type", out var t) ? t.GetString() : null;
                    if (type == "state")
                    {
                        var state = EdgeState.Parse(root);
                        Current = state;
                        StateChanged?.Invoke(state);
                    }
                    else if (type == "result" && root.TryGetProperty("id", out var idElement) &&
                             _pending.TryRemove(idElement.GetString() ?? "", out var tcs))
                    {
                        var ok = root.TryGetProperty("ok", out var okElement) && okElement.ValueKind == JsonValueKind.True;
                        var error = root.TryGetProperty("error", out var e) ? e.GetString() : null;
                        try
                        {
                            var listing = root.TryGetProperty("recovery", out var catalog)
                                ? catalog.Deserialize<RecoveryListing>(JsonSerializerOptions.Web) : null;
                            var jobId = root.TryGetProperty("jobId", out var job) && job.ValueKind == JsonValueKind.String
                                ? job.GetString() : null;
                            long? elapsedMs = root.TryGetProperty("elapsedMs", out var offset) && offset.ValueKind == JsonValueKind.Number &&
                                offset.TryGetInt64(out var ms) && ms >= 0 ? ms : null;
                            tcs.TrySetResult(new EdgeCommandResult(ok, error, listing, jobId, elapsedMs));
                        }
                        catch (JsonException)
                        {
                            tcs.TrySetResult(new(false, "Invalid recovery response."));
                        }
                    }
                }
                catch (JsonException)
                {
                    Log("[app] Unparseable node output omitted.");
                }
            }
        }
        finally
        {
            _ = _input?.CloseAsync();
            foreach (var pending in _pending.Values) pending.TrySetResult(new EdgeCommandResult(false, "The Edge node exited."));
            _pending.Clear();
            var code = process.HasExited ? process.ExitCode.ToString() : "?";
            Log($"--- {DateTime.Now:O} node exited ({code})");
            Exited?.Invoke($"The Edge node exited (code {code}). See {_logPath}.");
        }
    }

    private void ReadStderr(Process process)
    {
        string? line;
        while ((line = process.StandardError.ReadLine()) is not null) Log(line);
    }

    private void RotateLog()
    {
        try
        {
            var info = new FileInfo(_logPath);
            if (info.Exists && info.Length > 8 * 1024 * 1024)
                File.Move(_logPath, _logPath + ".1", overwrite: true);
        }
        catch (IOException)
        {
            // A locked log is not a reason to refuse to start.
        }
    }

    // Invoked only by the explicit second confirmation in the shutdown dialog.
    public bool EmergencyExit()
    {
        var process = _process;
        if (!_closing || process is null) return false;
        try
        {
            if (process.HasExited) return false;
            process.Kill(entireProcessTree: true);
            return true;
        }
        catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception)
        {
            return false;
        }
    }

    public async ValueTask DisposeAsync()
    {
        _closing = true;
        var process = _process;
        if (process is not null)
        {
            if (_input is not null) await _input.CloseAsync().ConfigureAwait(false);
            if (!process.HasExited)
            {
                // Keep both readers alive for the terminal state, even on an old
                // node which may still be saving. Never kill on a timer.
                await process.WaitForExitAsync().ConfigureAwait(false);
            }
            await Task.WhenAll(_stdout ?? Task.CompletedTask, _stderr ?? Task.CompletedTask).ConfigureAwait(false);
            _process = null;
            process.Dispose();
        }
        lock (_logLock)
        {
            _log?.Dispose();
            _log = null;
        }
    }
}

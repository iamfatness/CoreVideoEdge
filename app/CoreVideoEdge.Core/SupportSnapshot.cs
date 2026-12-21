using System.IO.Compression;
using System.Text;
using System.Text.Json;

namespace CoreVideoEdge;

// Use only typed counters, controlled categories and our own assembly version.
// Do not reflect the state, logs, settings or an arbitrary exception into a bundle.
public sealed class SupportSnapshot
{
    private SupportSnapshot(string summary, string json) => (Summary, Diagnostics) = (summary, json);
    public string Summary { get; }
    public string Diagnostics { get; }
    public string Preview => Summary + "\n\n" + Diagnostics;

    public static SupportSnapshot Capture(EdgeState s, bool lost = false)
    {
        static string? Category(string? value, params string[] choices) =>
            value is null ? null : choices.Contains(value, StringComparer.Ordinal) ? value : "unknown";
        var routes = s.Subscriptions.Take(8).Select(x =>
        {
            var person = x.Present ? s.Participants?.FirstOrDefault(p => p.Id == x.ParticipantId && p.Slot == x.Slot) : null;
            return new { x.Slot, x.Iso, x.Present, x.ConfirmationRequired, requestedHeight = x.Resolution,
                x.ZoomGranted, x.ZoomRefusedCode, x.ZoomFailed, receivedWidth = person?.ReceivedWidth, receivedHeight = person?.ReceivedHeight,
                receiving = person?.Receiving, belowRequest = person?.ReceivedHeight is int h && h < x.Resolution };
        }).ToArray();
        var files = s.Streams.Take(8).Select(x => new { x.Slot,
            state = Category(x.State, "opening", "recording", "finalizing", "finalized", "failed"),
            encoder = Category(x.Encoder, "hardware", "software"), x.Width, x.Height, x.VideoFrames, x.VideoLost,
            x.VideoDropped, x.EncoderBacklogPeak, x.HeldRepeats, x.CadenceRepeats, x.AudioLostPackets,
            x.SilenceSamples, x.WriterHeartbeatMs, x.MsSinceGrowth, x.ProbeFailed, warning = x.Warning != null }).ToArray();
        var phase = Category(s.RecordingPhase, "idle", "opening", "recording", "stopping", "finalized", "incomplete");
        var problems = files.Count(x => x.warning || x.VideoLost > 0 || x.VideoDropped > 0 || x.AudioLostPackets > 0 ||
            x.WriterHeartbeatMs >= 5000 || x.ProbeFailed || x.state == "failed");
        var held = routes.Count(x => !x.Present);
        var runway = s.Recording && !lost ? s.RemainingSeconds : null;
        var summary = new List<string> {
            "CoreVideo Edge recording diagnostics",
            lost ? "Control lost. Values are from the last state. Verify the take before reuse." :
                $"Recording status {phase ?? "unreported"}.",
            $"{routes.Length} routed, {held} held, {routes.Count(x => x.belowRequest)} below requested resolution.",
            $"{files.Length} ISO files reported, {problems} with faults or warnings.",
            runway is long seconds ? $"Estimated usable recording time {seconds / 60} min." : "Recording runway unavailable."
        };
        if (held > 0) summary.Add("Verify returning guests on Routing before restoring talkback.");
        if (problems > 0 || s.RecordingWarnings.Count != 0) summary.Add("Check Record and verify both tracks after stopping.");
        if (runway is < 1800) summary.Add("Check available space and plan a safe stop.");
        var json = JsonSerializer.Serialize(new {
            schemaVersion = 1, appVersion = typeof(SupportSnapshot).Assembly.GetName().Version?.ToString(),
            runtime = Environment.Version.ToString(), osBuild = Environment.OSVersion.Version.Build,
            logicalProcessors = Environment.ProcessorCount, lost,
            engine = Category(s.EngineKind, "fake", "zoom"), s.EngineOn, s.RawMediaActive, s.MovingRooms,
            engineWarningCount = s.EngineWarnings.Count, configurationErrorCount = s.ConfigErrors.Count,
            recording = new { phase, s.RecordingBusy, s.RecordingElapsedMs, remainingSeconds = runway,
                s.ReserveBytes, s.ObservedBytesPerSecond, warningCount = s.RecordingWarnings.Count, files },
            routes, relay = Category(s.Feeds?.Mode, "off", "ndi", "srt"), encrypted = s.Feeds?.SrtEncrypted,
            feeds = s.Feeds?.Slots.Take(8).Select(x => new {x.Slot, x.FramesSent, x.FramesSkipped, x.Receivers, x.Connected,
                state = Category(x.State, "starting", "waiting", "sending", "failed"), error = x.Error != null }),
            comms = s.Comms is null ? null : new {s.Comms.Available, s.Comms.Underruns, s.Comms.SendErrors}
        }, new JsonSerializerOptions(JsonSerializerDefaults.Web) { WriteIndented = true });
        return new(string.Join("\n", summary), json);
    }

    public string Save(string directory)
    {
        var path = Path.Combine(directory, $"CoreVideo-support-{Guid.NewGuid():N}.zip");
        using var file = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None);
        using var zip = new ZipArchive(file, ZipArchiveMode.Create);
        void Add(string name, string content)
        {
            using var writer = new StreamWriter(zip.CreateEntry(name).Open(), new UTF8Encoding(false));
            writer.Write(content);
        }
        Add("summary.txt", Summary);
        Add("diagnostics.json", Diagnostics);
        return Path.GetFileName(path);
    }
}

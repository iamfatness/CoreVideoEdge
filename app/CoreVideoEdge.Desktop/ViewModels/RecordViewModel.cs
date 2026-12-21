using System.Collections.ObjectModel;
using System.Windows.Input;

namespace CoreVideoEdge.Desktop.ViewModels;

public sealed class IsoRowViewModel : ObservableObject
{
    public IsoRowViewModel(int slot) => Slot = slot;

    public int Slot { get; }
    public string SlotTag => $"S{Slot}";
    public string Name { get; private set; } = "";
    public string FileName { get; private set; } = "";
    public string FilePath { get; private set; } = "";
    public string Duration { get; private set; } = "";
    public string Frames { get; private set; } = "";
    public string Lost { get; private set; } = "";
    public bool LostNonZero { get; private set; }
    public string Held { get; private set; } = "";
    public string MediaDetail { get; private set; } = "";
    public string Cadence { get; private set; } = "";
    public double? AudioDb { get; private set; }
    public bool MeterVisible => AudioDb is not null;
    public string Size { get; private set; } = "";
    public string Tag { get; private set; } = "";
    public Tone TagTone { get; private set; }
    public bool Failed { get; private set; }
    public string? Warning { get; private set; }
    public bool HasWarning => !string.IsNullOrEmpty(Warning);
    public string AccessibleName { get; private set; } = "";

    public void ApplyArmed(EdgeSubscription sub, EdgeParticipant? p)
    {
        Name = sub.Name;
        FileName = FilePath = Duration = Frames = Lost = Held = Cadence = Size = "";
        LostNonZero = false;
        AudioDb = p?.AudioDb;
        Tag = "ARMED";
        TagTone = Tone.Accent;
        Failed = false;
        Warning = sub.Present ? null : "Left the meeting. Start is refused while an ISO guest is away.";
        var received = p is { Receiving: true, ReceivedWidth: > 0, ReceivedHeight: > 0 }
            ? $"{p.ReceivedWidth}×{p.ReceivedHeight}" : "unavailable";
        MediaDetail = $"Requested {sub.Resolution}p · Receiving {received} · Encoder unchecked";
        AccessibleName = $"{SlotTag}, {Name}, ISO armed, {MediaDetail}";
        RaiseAll();
    }

    public void ApplyStream(EdgeIsoStream s, EdgeParticipant? p)
    {
        Name = s.Name;
        FilePath = s.Path;
        FileName = Path.GetFileName(s.Path);
        // Duration: seconds of audio actually written (48 kHz), a measured count.
        Duration = Format.Clock((s.AudioSamples + s.SilenceSamples) * 1000 / 48000);
        Frames = Format.Count(s.VideoFrames);
        var lost = s.VideoLost + (s.VideoDropped ?? 0);
        Lost = Format.Count(lost);
        LostNonZero = lost > 0;
        Held = s.HeldRepeats is long held && held > 0 ? $"held {Format.Count(held)}, source stalled" : s.HeldRepeats is not null ? "0" : "";
        Cadence = s.CadenceRepeats is long rep && s.CadenceSkipped is long skip ? $"+{Format.Count(rep)} / −{Format.Count(skip)}" : "";
        AudioDb = s.State is "recording" or "opening" ? p?.AudioDb : null;
        Size = s.Bytes is long b ? Format.Bytes(b)
            : s.ProbeFailed ? "Unknown" : s.ObservedBytes is long live ? $"{Format.Bytes(live)} observed" : "";
        (Tag, TagTone) = s.State switch
        {
            "opening" => ("OPENING", Tone.Warn),
            "recording" when s.WriterHeartbeatMs >= 5000 => ("WRITER STALLED", Tone.Warn),
            "recording" when s.MsSinceVideo > 3000 => ("INPUT STALLED", Tone.Warn),
            "recording" => ("REC", Tone.Rec),
            "finalizing" => ("FINALIZING", Tone.Warn),
            "finalized" => ("SAVED", Tone.Live),
            "failed" => ("FAILED", Tone.Error),
            _ => (s.State.ToUpperInvariant(), Tone.Neutral),
        };
        Failed = s.State == "failed";
        var input = s.Width is > 0 && s.Height is > 0 ? $"{s.Width}×{s.Height}" : "unknown";
        var backlog = s.EncoderBacklogPeak is long peak ? $" · Peak queue {peak}" : "";
        var audio = s.AudioLostPackets > 0 ? $" · Lost audio packets {s.AudioLostPackets}" : "";
        var silence = s.SilenceSamples > 0 ? $" · Inserted silence {s.SilenceSamples / 48000d:F1} s" : "";
        MediaDetail = $"Last input {input} · Encoder {s.Encoder ?? "unknown"}{backlog}{audio}{silence}";
        Warning = s.Warning;
        AccessibleName = $"{SlotTag}, {Name}, {Tag.ToLowerInvariant()}, {Frames} frames, lost {Lost}, {MediaDetail}" + (HasWarning ? $", {Warning}" : "");
        RaiseAll();
    }

    private void RaiseAll()
    {
        foreach (var n in new[]
                 {
                     nameof(Name), nameof(FileName), nameof(FilePath), nameof(Duration), nameof(Frames), nameof(Lost),
                     nameof(LostNonZero), nameof(Held), nameof(MediaDetail), nameof(Cadence), nameof(AudioDb), nameof(MeterVisible), nameof(Size),
                     nameof(Tag), nameof(TagTone), nameof(Failed), nameof(Warning), nameof(HasWarning), nameof(AccessibleName),
                 })
            Raise(n);
    }
}

// Record: folder, format, start/stop and the per-ISO table. Brief section 4.4.
public sealed partial class RecordViewModel : ObservableObject
{
    private readonly MainViewModel _main;
    private string _prefix = "";
    private string? _folderError;
    private string? _formatError;
    private string? _actionError;
    private int? _pendingFormat;  // height awaiting the node
    private bool _starting;
    private bool _stopping;
    private bool _confirmStop;
    private string? _confirmTakeId;
    private int _startingCount;

    public RecordViewModel(MainViewModel main)
    {
        _main = main;
        Recovery = new RecoveryViewModel(main);
        MarkCommand = new AsyncCommand(MarkAsync, main.ReportError, () => CanMark && !string.IsNullOrWhiteSpace(MarkerLabel));
        CheckStorageCommand = new AsyncCommand(() => CheckStorageAsync(false), main.ReportError,
            () => SupportsPlan && !PlanLocked && TryReadPlan(out _, out _));
        RehearseStorageCommand = new AsyncCommand(() => CheckStorageAsync(true), main.ReportError,
            () => SupportsSustained && !PlanLocked && TryReadPlan(out var minutes, out _) && minutes > 0);
        ChangeFolderCommand = new AsyncCommand(ChangeFolderAsync, main.ReportError, () => !Locked);
        OpenFolderCommand = new RelayCommand(() =>
        {
            var dir = S?.SessionDir ?? S?.RecordFolder;
            if (!string.IsNullOrEmpty(dir)) _main.Shell.OpenFolder(dir);
        });
        SetHeightCommand = new AsyncCommand(p => SetHeightAsync(Convert.ToInt32(p)), main.ReportError, _ => !Locked);
        PrimaryCommand = new AsyncCommand(PrimaryAsync, main.ReportError, () => PrimaryEnabled);
        ConfirmStopCommand = new AsyncCommand(StopAsync, main.ReportError);
        CancelStopCommand = new RelayCommand(() => { _confirmStop = false; RaiseAll(); });
        SavePrefixCommand = new AsyncCommand(SavePrefixAsync, main.ReportError, () => !Locked);
    }

    public RecoveryViewModel Recovery { get; }
    public AsyncCommand ChangeFolderCommand { get; }
    public ICommand OpenFolderCommand { get; }
    public AsyncCommand SetHeightCommand { get; }
    public AsyncCommand PrimaryCommand { get; }
    public AsyncCommand ConfirmStopCommand { get; }
    public ICommand CancelStopCommand { get; }
    public AsyncCommand SavePrefixCommand { get; }
    public ObservableCollection<IsoRowViewModel> Rows { get; } = new();

    // Persists folder/prefix to edge.json; set by the app (null in tests/screenshots).
    public Action<string?, string?>? SaveSettings { get; set; }

    public AsyncCommand MarkCommand { get; }
    private string _markerLabel = "", _markerStatus = "";
    private string? _markerTake;
    public string MarkerLabel
    {
        get => _markerLabel;
        set { if (Set(ref _markerLabel, value)) MarkCommand.NotifyCanExecuteChanged(); }
    }
    public string MarkerStatus { get => _markerStatus; private set => Set(ref _markerStatus, value); }
    public bool CanMark => S is { Markers: true, RecordingPhase: "recording", TakeId.Length: > 0, Recording: true } && !_main.IsLost;
    private async Task MarkAsync()
    {
        if (!CanMark) return;
        var label = MarkerLabel;
        var takeId = S!.TakeId;
        var result = await _main.SendAsync("mark-take", new { takeId, label });
        if (takeId != S?.TakeId) return;
        MarkerStatus = result.Ok && result.ElapsedMs is long ms
            ? $"Marker queued at {ms / 1000.0:F3} s" : result.Error ?? "Marker unconfirmed.";
        if (result.Ok && label == MarkerLabel) MarkerLabel = "";
    }

    private EdgeState? S => _main.State;
    public bool Recording => S?.Recording == true;
    public bool Opening => S?.RecordingPhase == "opening" && !_stopping;
    public bool Locked => S?.RecordingBusy == true || _starting || _stopping;

    // ------------------------------------------------------------ folder

    public string Folder => S?.RecordFolder ?? "";
    public bool HasFolder => Folder.Length > 0;
    public string FolderShort => HasFolder ? Format.MiddleTruncate(Folder, 56) : "No folder chosen";
    public string FreeText
    {
        get
        {
            if (!HasFolder || _main.FreeBytes is not long free) return "";
            var vol = _main.SampleVolume;
            return $"{Format.Bytes(free)} free{(vol is null ? "" : $" on {vol}")}";
        }
    }
    public Tone FreeTone => _main.DiskTone;
    public string? FolderError => _folderError ?? (HasFolder && _main.FolderExists == false && !Locked
        ? "This folder does not exist. The node creates it at start, or choose another folder." : null);
    public bool FolderErrorVisible => FolderError is not null;

    public string Prefix { get => _prefix; set => Set(ref _prefix, value); }

    private async Task ChangeFolderAsync()
    {
        var path = await _main.Shell.PickFolderAsync(HasFolder ? Folder : null);
        if (string.IsNullOrEmpty(path)) return;
        var result = await _main.SendAsync("set-record-folder", new { path });
        _folderError = result.Ok ? null : result.Error;
        if (result.Ok) SaveSettings?.Invoke(path, null);
        RaiseAll();
    }

    private async Task SavePrefixAsync()
    {
        var prefix = _prefix.Trim();
        if (prefix == S?.FilePrefix) return;
        var result = await _main.SendAsync("set-file-prefix", new { prefix });
        _folderError = result.Ok ? null : result.Error;
        if (result.Ok) SaveSettings?.Invoke(null, prefix);
        RaiseAll();
    }

    // ------------------------------------------------------------ format

    public int Height => _pendingFormat ?? S?.RecordFormat?.Height ?? 0;
    public bool FormatKnown => S?.RecordFormat is not null;
    public bool Is1080 => Height == 1080;
    public bool Is720 => Height == 720;
    public bool FormatPending => _pendingFormat is not null;
    public string? FormatError => _formatError;
    public bool FormatErrorVisible => _formatError is not null;
    public string LockedNote => Recording ? "Locked while recording" : "";

    // The frame rate moved to each routed slot on Routing (owner 2026-11-09).
    private async Task SetHeightAsync(int height)
    {
        if (S?.RecordFormat is { } current && current.Height == height) return;
        _formatError = null;
        _pendingFormat = height;
        RaiseAll();
        var result = await _main.SendAsync("set-record-format", new { height });
        if (!result.Ok)
        {
            _formatError = result.Error;
            _pendingFormat = null;
        }
        RaiseAll();
    }

    // ------------------------------------------------------------ start / stop

    public int ArmedCount => S?.Subscriptions.Count(x => x.Iso) ?? 0;

    // Why Start is refused, stated before the operator tries.
    public string? StartBlockedReason
    {
        get
        {
            var s = S;
            if (s is null) return "The Edge node is not running.";
            if (s.Recording) return null;
            if (SupportsPlan && !TryReadPlan(out _, out _)) return "Correct the recording plan.";
            if (_checking) return "Checking storage.";
            if (!s.InMeeting) return "Join a meeting first.";
            if (s.MovingRooms) return "Wait for the room move to finish.";
            if (s.EngineOn == false) return "Engine is off. Turn it on in Connect.";
            if (s.RawMediaActive != true) return "Zoom raw media is not active yet. The host has to allow this node to record.";
            if (ArmedCount == 0) return "No ISO sources armed. Arm participants in the ISO band on Routing.";
            if (!HasFolder) return "Choose a record folder.";
            if (s.Subscriptions.Any(x => x.Iso && !x.Present)) return "An armed ISO guest has left the meeting. Disarm them or wait for them.";
            return null;
        }
    }

    public bool PrimaryEnabled => !Busy && !_main.IsLost && (Recording || (!Locked && StartBlockedReason is null));
    public bool ConfirmStopVisible => _confirmStop && Recording;
    public bool Busy => _starting || _stopping || S?.RecordingPhase is "opening" or "stopping";

    public string PrimaryText
    {
        get
        {
            if (_main.IsLost && Locked) return "Recording status unknown";
            if (Opening) return "Opening ISO files…";
            if (_starting && S?.RecordingPhase != "stopping") return $"Starting {Format.Plural(_startingCount, "ISO file", "ISO files")}…";
            if (_stopping || S?.RecordingPhase == "stopping")
            {
                var total = S?.Streams.Count ?? 0;
                var closed = S?.Streams.Count(x => x.State is "finalized" or "failed") ?? 0;
                return total > 0 ? $"Finalizing files… {closed} of {total} closed" : "Finalizing files…";
            }
            return Recording ? "Stop recording" : "Start recording";
        }
    }
    public string PrimaryTimer => Recording && S?.RecordingElapsedMs is long ms ? Format.Clock(ms) : "";
    public string? ActionError => _actionError ?? (Recording ? null : StartBlockedReason);
    public bool ActionErrorIsFailure => _actionError is not null;
    public bool ActionErrorVisible => ActionError is not null;
    public string? RecordingWarning => S is { RecordingWarnings.Count: > 0 } state
        ? string.Join("\n", state.RecordingWarnings.Distinct()) : S?.RecordingWarning;
    public bool RecordingWarningVisible => !string.IsNullOrEmpty(RecordingWarning);

    private Task PrimaryAsync()
    {
        if (Recording)
        {
            _confirmTakeId = S?.TakeId;
            _confirmStop = true;  // stopping closes every file: confirm inline
            RaiseAll();
            return Task.CompletedTask;
        }
        return StartAsync();
    }

    public async Task StartAsync()
    {
        _actionError = null;
        _starting = true;
        _startingCount = ArmedCount;
        RaiseAll();
        try
        {
            object? fields = null;
            long plannedMinutes = 0, reserveBytes = 0;
            if (SupportsPlan)
            {
                if (!TryReadPlan(out plannedMinutes, out reserveBytes))
                {
                    _actionError = "Correct the recording plan.";
                    return;
                }
                fields = CurrentCheck(plannedMinutes, reserveBytes) is { } report
                    ? new { plannedMinutes, reserveBytes, configurationRevision = report.ConfigurationRevision }
                    : new { plannedMinutes, reserveBytes };
            }
            var result = await _main.SendAsync("record-start", fields);
            if (result.Ok && fields is not null) SavePlan?.Invoke(plannedMinutes, reserveBytes);
            if (!result.Ok) _actionError = result.Error;
        }
        finally
        {
            _starting = false;
            RaiseAll();
        }
    }

    public async Task StopAsync()
    {
        var expectedTakeId = _confirmStop ? _confirmTakeId : S?.TakeId;
        _confirmStop = false;
        _actionError = null;
        _stopping = true;
        RaiseAll();
        try
        {
            var result = await _main.SendAsync("record-stop", expectedTakeId is null ? null : new { expectedTakeId });
            if (!result.Ok) _actionError = result.Error;
        }
        finally
        {
            _stopping = false;
            RaiseAll();
        }
    }

    // ------------------------------------------------------------ table

    public bool TableVisible => Rows.Count > 0;
    public bool EmptyVisible => Rows.Count == 0;
    public string TableTitle => Recording ? "ISO files" : S?.Streams.Count > 0 ? "Last take" : "Armed for the next take";

    public void Apply(EdgeState s)
    {
        if (_markerTake != s.TakeId)
        {
            _markerTake = s.TakeId;
            MarkerLabel = MarkerStatus = "";
        }
        ApplyPlan(s);
        Recovery.Apply(s);
        if (_pendingFormat is { } pf && s.RecordFormat is { } rf && rf.Height == pf) _pendingFormat = null;
        if (!_prefixEditing) _prefix = s.FilePrefix;
        if (!s.Recording || s.TakeId != _confirmTakeId) _confirmStop = false;

        // Live or last-take streams win; otherwise the armed list for the next take.
        var wanted = new List<(int Slot, Action<IsoRowViewModel> Apply)>();
        if (s.Streams.Count > 0)
        {
            foreach (var st in s.Streams.OrderBy(x => x.Slot))
            {
                var p = s.Participants?.FirstOrDefault(x => x.Id == st.ParticipantId);
                wanted.Add((st.Slot, r => r.ApplyStream(st, p)));
            }
        }
        if (!s.RecordingBusy && s.Streams.Count == 0)
        {
            foreach (var sub in s.Subscriptions.Where(x => x.Iso).OrderBy(x => x.Slot))
            {
                var p = s.Participants?.FirstOrDefault(x => x.Id == sub.ParticipantId);
                wanted.Add((sub.Slot, r => r.ApplyArmed(sub, p)));
            }
        }
        for (var i = Rows.Count - 1; i >= 0; --i)
            if (wanted.All(w => w.Slot != Rows[i].Slot)) Rows.RemoveAt(i);
        for (var index = 0; index < wanted.Count; ++index)
        {
            var (slot, apply) = wanted[index];
            var row = Rows.FirstOrDefault(r => r.Slot == slot);
            if (row is null)
            {
                row = new IsoRowViewModel(slot);
                Rows.Insert(Math.Min(index, Rows.Count), row);
            }
            apply(row);
        }
        RaiseAll();
    }

    private bool _prefixEditing;
    public void SetPrefixEditing(bool editing) => _prefixEditing = editing;

    public void Tick() => RaiseAll();

    private void RaiseAll()
    {
        foreach (var n in Names) Raise(n);
        Raise(nameof(CanMark));
        MarkCommand.NotifyCanExecuteChanged();
        CheckStorageCommand.NotifyCanExecuteChanged();
        RehearseStorageCommand.NotifyCanExecuteChanged();
        ChangeFolderCommand.NotifyCanExecuteChanged();
        SetHeightCommand.NotifyCanExecuteChanged();
        PrimaryCommand.NotifyCanExecuteChanged();
        SavePrefixCommand.NotifyCanExecuteChanged();
    }

    private static readonly string[] Names =
    [
        nameof(SupportsSustained), nameof(PlanSummary), nameof(SupportsPlan), nameof(PlanLocked),
        nameof(Recording), nameof(Opening), nameof(Locked), nameof(Folder), nameof(HasFolder), nameof(FolderShort), nameof(FreeText), nameof(FreeTone),
        nameof(FolderError), nameof(FolderErrorVisible), nameof(Prefix), nameof(Height), nameof(FormatKnown),
        nameof(Is1080), nameof(Is720), nameof(FormatPending), nameof(FormatError),
        nameof(FormatErrorVisible), nameof(LockedNote), nameof(ArmedCount), nameof(StartBlockedReason), nameof(PrimaryEnabled),
        nameof(ConfirmStopVisible), nameof(Busy), nameof(PrimaryText), nameof(PrimaryTimer), nameof(ActionError),
        nameof(ActionErrorIsFailure), nameof(ActionErrorVisible), nameof(RecordingWarning), nameof(RecordingWarningVisible),
        nameof(TableVisible), nameof(EmptyVisible), nameof(TableTitle),
    ];
}

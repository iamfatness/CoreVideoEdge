namespace CoreVideoEdge.Desktop.ViewModels;

public sealed class RecoveryViewModel : ObservableObject
{
    private readonly MainViewModel _main;
    private bool _scanning;
    private bool _requesting;
    private MediaJobState? _job;
    private RecoveryTake? _jobTake;
    private MediaJobState? SelectedJob => _jobTake is not null && ReferenceEquals(_jobTake, Selected)
        && !_main.IsLost ? _job : null;
    private bool _wasBusy;
    private bool _checked;
    private bool _supported;
    private string _message = "Recovery requires a compatible node.";
    private IReadOnlyList<RecoveryTake> _takes = [];
    private RecoveryTake? _selected;

    public RecoveryViewModel(MainViewModel main)
    {
        _main = main;
        Verify = new AsyncCommand(() => StartJobAsync(false), main.ReportError, () => CanVerify);
        Recover = new AsyncCommand(() => StartJobAsync(true), main.ReportError, () => CanVerify);
        Backup = new AsyncCommand(() => StartJobAsync(true, true), main.ReportError,
            () => CanVerify && _main.State?.Backup == true && Selected?.Status == "closed");
        CancelJob = new AsyncCommand(CancelAsync, main.ReportError, () => JobRunning);
        OpenCopy = new RelayCommand(() => _main.Shell.OpenFolder(SelectedJob!.Destination!),
            () => CanScan && HasCopy);
        Refresh = new AsyncCommand(() => ScanAsync(false), main.ReportError, () => CanScan);
        Inspect = new AsyncCommand(() => ScanAsync(true), main.ReportError, () => CanScan);
        Open = new RelayCommand(() => _main.Shell.OpenFolder(Selected!.Directory),
            () => CanScan && Selected is { Status: not ("unavailable" or "identity-conflict") });
        Defer = new RelayCommand(() => { Selected = null; Message = "Deferred. Refresh to inspect the take again."; },
            () => Selected is not null && !JobRunning);
    }

    public AsyncCommand Refresh { get; }
    public AsyncCommand Inspect { get; }
    public RelayCommand Open { get; }
    public RelayCommand Defer { get; }
    public AsyncCommand Verify { get; }
    public AsyncCommand Recover { get; }
    public AsyncCommand Backup { get; }
    public AsyncCommand CancelJob { get; }
    public RelayCommand OpenCopy { get; }
    private bool CanScan => _supported && !_requesting && !JobRunning && !_scanning && !_wasBusy && !_main.IsLost;
    private bool CanVerify => CanScan && _main.State?.MediaJobs == true &&
        Selected is { TakeId: not null, Files.Length: > 0, Status: not ("unavailable" or "identity-conflict") };
    public bool JobRunning => _job?.Running == true;
    public bool HasCopy => SelectedJob is { Destination.Length: > 0, Running: false,
        Operation: "backup-take" or "recover-copy" } job && job.Files.Any(x => x.Status == "verified");
    public string JobText
    {
        get
        {
            if (!_supported) return "";
            if (_main.State?.MediaJobs != true) return "Verification requires a compatible node.";
            if (SelectedJob is not { } job) return "";
            var rows = new List<string> { $"{(job.Operation == "backup-take" ? "Handoff copy" : job.Operation == "recover-copy" ? "Recovery copy" : "Verification")} · {job.Status}" };
            if (!string.IsNullOrEmpty(job.Message)) rows.Add(job.Message);
            if (job.Running && job.File is not null) rows.Add(job.File);
            foreach (var file in job.Files)
            {
                rows.Add($"{file.File} · {file.Status}");
                AddTracks(rows, "Original", file.Source);
                AddTracks(rows, "Copy", file.Copy);
            }
            return string.Join("\n", rows);
        }
    }

    private static void AddTracks(List<string> rows, string label, DecodeSummary? summary)
    {
        if (summary is null) return;
        if (summary.Tracks.Length == 0) rows.Add($"{label} · no tracks decoded");
        foreach (var track in summary.Tracks)
        {
            var at = track.EndpointUs is long us ? $"{us / 1e6:F3} s" : "unknown";
            var result = track.Decoded ? "decoded" : track.Failure switch
            {
                "launch" or "wait" or "pipe" or "deadline" or "no-progress" or "cancelled"
                    or "decoder-error" or "decoder-exit" or "invalid-output" or "truncated-output"
                    or "no-frames" => $"partial ({track.Failure})",
                _ => "partial"
            };
            rows.Add($"{label} {track.Kind} · {at} · {result}");
        }
    }

    // The node repeats its last snapshot, even across catalog changes. Keep unrelated
    // active jobs cancellable without assigning their results to a catalog entry.
    private void ObserveJob(MediaJobState? snapshot)
    {
        if (snapshot is null) return;
        if (_job is not null && _job.JobId == snapshot.JobId && _job.TakeId == snapshot.TakeId
            && _job.Operation == snapshot.Operation)
            _job = snapshot;
        else if (snapshot.Running)
        {
            _jobTake = null;
            _job = snapshot;
        }
    }

    private async Task StartJobAsync(bool copy, bool backup = false)
    {
        var take = Selected;
        if (take?.TakeId is not { } takeId) return;
        _requesting = true;
        NotifyCommands();
        try
        {
            var destination = copy ? await _main.Shell.PickFolderAsync(null) : null;
            if (copy && string.IsNullOrEmpty(destination)) return;
            if (!ReferenceEquals(Selected, take) || _wasBusy || !_supported || _main.IsLost || JobRunning) return;
            _jobTake = null;
            _job = null;
            NotifyCommands();
            var command = backup ? "backup-take" : copy ? "recover-copy" : "verify-take";
            var reply = copy ? await _main.SendAsync(command, new { takeId, destination })
                             : await _main.SendAsync("verify-take", new { takeId });
            if (!reply.Ok || reply.JobId is null) Message = reply.Error ?? "Job status unknown.";
            else if (_supported && _main.State?.MediaJobs == true)
            {
                _jobTake = take;
                _job = new(reply.JobId, takeId, command, "queued", "", null, destination, []);
                // A fast job may finish before its command reply is dispatched.
                ObserveJob(_main.State.MediaJob);
            }
        }
        finally
        {
            _requesting = false;
            NotifyCommands();
        }
    }

    private async Task CancelAsync()
    {
        var result = await _main.SendAsync("cancel-job", new { jobId = _job?.JobId });
        if (!result.Ok) Message = result.Error ?? "Cancellation unconfirmed.";
    }
    public string Message { get => _message; private set => Set(ref _message, value); }
    public IReadOnlyList<RecoveryTake> Takes { get => _takes; private set => Set(ref _takes, value); }
    public RecoveryTake? Selected
    {
        get => _selected;
        set
        {
            if (!Set(ref _selected, value)) return;
            NotifyCommands();
        }
    }

    public string Details => Selected is not { } take ? "" :
        $"{take.Directory}\n{take.Files?.Length ?? 0} ISO files found. " +
        (take.LastEventMs is long at ? $"Last event at {Format.Clock(at)}. " : "") +
        (take.Warning is { } warning ? $"Journal warning ({warning}). " : "") +
        (take.TemporaryManifest ? "Manifest replacement interrupted. " : "") +
        (take.Status == "unavailable" ? "Reconnect the original drive and refresh." :
         take.Status == "identity-conflict" ? "Take IDs disagree. Inspect the original separately." :
         SelectedJob is { Status: "verified", Operation: "recover-copy" } ? "Recovery copy decoded. Check the original tracks below. Any loss is unknown." :
         SelectedJob is { Status: "verified", Operation: "backup-take" } ? "Original tracks decoded. Copy hashes match. Check gaps and duration separately." :
         SelectedJob is { Status: "verified", Operation: "verify-take" } ? "Original tracks decoded. " +
            (take.Status == "closed" ? "Check gaps and duration separately." : "Any loss is unknown.") :
         "Media unverified. Any loss is unknown.");

    public void Apply(EdgeState state)
    {
        if (state.RecoveryCatalog && state.MediaJobs) ObserveJob(state.MediaJob);
        else
        {
            _job = null;
            _jobTake = null;
        }
        var released = _wasBusy && !state.RecordingBusy;
        _wasBusy = state.RecordingBusy;
        _supported = state.RecoveryCatalog;
        if (!_supported)
        {
            _checked = false;
            Message = "Recovery requires a compatible node.";
            Selected = null;
            Takes = [];
        }
        if (released) _checked = false;
        if (CanScan && !_checked)
        {
            _checked = true;
            Refresh.Execute(null);
        }
        NotifyCommands();
    }

    private void NotifyCommands()
    {
        Raise(nameof(Details));
        Raise(nameof(JobText));
        Raise(nameof(JobRunning));
        Raise(nameof(HasCopy));
        Verify.NotifyCanExecuteChanged();
        Recover.NotifyCanExecuteChanged();
        Backup.NotifyCanExecuteChanged();
        CancelJob.NotifyCanExecuteChanged();
        OpenCopy.NotifyCanExecuteChanged();
        Defer.NotifyCanExecuteChanged();
        Refresh.NotifyCanExecuteChanged();
        Inspect.NotifyCanExecuteChanged();
        Open.NotifyCanExecuteChanged();
    }

    private async Task ScanAsync(bool choose)
    {
        _scanning = true;
        NotifyCommands();
        try
        {
            var folder = choose ? await _main.Shell.PickFolderAsync(_main.State?.RecordFolder) : null;
            if (choose && string.IsNullOrEmpty(folder)) return;
            if (_wasBusy || JobRunning) return;
            _jobTake = null;
            _job = null;
            Message = "Looking for takes…";
            Selected = null;
            Takes = [];
            var result = await _main.SendAsync("list-recovery", choose ? new { root = folder } : null);
            if (!result.Ok || result.Recovery is not { } report)
            {
                Message = result.Error ?? "Recovery scan unavailable.";
                return;
            }
            Takes = report.Takes.OrderBy(t => t.Status == "closed").ToArray();
            var count = Takes.Count(t => t.Status != "closed");
            Message = $"{count} to inspect. {report.SkippedLocked} in use. " +
                (report.SkippedLocked > 0 ? "Refresh after the writers close. " : "") +
                (report.Rejected > 0 ? $"{report.Rejected} inaccessible or unsupported. " : "") +
                (report.Truncated ? "Partial list. Choose a take folder." : "");
            Selected = Takes.FirstOrDefault();
            if (!choose && (count > 0 || report.SkippedLocked > 0))
                _main.ShowToast(count > 0 ? "Check Recovery in Record for interrupted or unverified takes."
                    : "A take is still in use. Refresh Recovery in Record after the writers close.");
        }
        finally
        {
            _scanning = false;
            NotifyCommands();
        }
    }
}

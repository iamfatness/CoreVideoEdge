namespace CoreVideoEdge.Desktop.ViewModels;

public sealed class RecoveryViewModel : ObservableObject
{
    private readonly MainViewModel _main;
    private bool _scanning;
    private bool _requesting;
    private MediaJobState? _job;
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
        OpenCopy = new RelayCommand(() => _main.Shell.OpenFolder(_job!.Destination!),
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
    public bool HasCopy => _job is { Destination.Length: > 0, Running: false } &&
        _job.TakeId == Selected?.TakeId && _job.Files.Any(x => x.Status == "verified");
    public string JobText
    {
        get
        {
            if (!_supported) return "";
            if (_main.State?.MediaJobs != true) return "Verification requires a compatible node.";
            if (_job is not { } job || job.TakeId != Selected?.TakeId) return "";
            var rows = new List<string> { $"{(job.Operation == "backup-take" ? "Handoff copy" : job.Operation == "recover-copy" ? "Recovery copy" : "Verification")} · {job.Status}" };
            if (!string.IsNullOrEmpty(job.Message)) rows.Add(job.Message);
            if (job.Running && job.File is not null) rows.Add(job.File);
            foreach (var file in job.Files)
            {
                rows.Add($"{file.File} · {file.Status}");
                foreach (var track in (file.Copy ?? file.Source)?.Tracks ?? [])
                {
                    var at = track.EndpointUs is long us ? $"{us / 1e6:F3} s" : "unknown";
                    rows.Add($"{track.Kind} · {at} · {(track.Decoded ? "decoded" : "partial")}");
                }
            }
            return string.Join("\n", rows);
        }
    }

    private async Task StartJobAsync(bool copy, bool backup = false)
    {
        var takeId = Selected?.TakeId;
        if (takeId is null) return;
        _requesting = true;
        NotifyCommands();
        try
        {
            var destination = copy ? await _main.Shell.PickFolderAsync(null) : null;
            if (copy && string.IsNullOrEmpty(destination)) return;
            if (Selected?.TakeId != takeId || _wasBusy) return;
            var command = backup ? "backup-take" : copy ? "recover-copy" : "verify-take";
            var reply = copy ? await _main.SendAsync(command, new { takeId, destination })
                             : await _main.SendAsync("verify-take", new { takeId });
            if (!reply.Ok || reply.JobId is null) Message = reply.Error ?? "Job status unknown.";
            else if (_main.State?.MediaJob?.JobId != reply.JobId)
                _job = new(reply.JobId, takeId, command, "queued", "", null, destination, []);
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
         _job?.TakeId == take.TakeId && _job?.Status == "verified" ? "Decode passed. Check the intended duration separately." :
         "Media unverified. Any loss is unknown.");

    public void Apply(EdgeState state)
    {
        if (state.MediaJob is not null || !state.MediaJobs) _job = state.MediaJob;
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
            if (_wasBusy) return;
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

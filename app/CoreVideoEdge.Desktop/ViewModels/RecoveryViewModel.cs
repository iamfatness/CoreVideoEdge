namespace CoreVideoEdge.Desktop.ViewModels;

public sealed class RecoveryViewModel : ObservableObject
{
    private readonly MainViewModel _main;
    private bool _scanning;
    private bool _wasBusy;
    private bool _checked;
    private bool _supported;
    private string _message = "Recovery requires a compatible node.";
    private IReadOnlyList<RecoveryTake> _takes = [];
    private RecoveryTake? _selected;

    public RecoveryViewModel(MainViewModel main)
    {
        _main = main;
        Refresh = new AsyncCommand(() => ScanAsync(false), main.ReportError, () => CanScan);
        Inspect = new AsyncCommand(() => ScanAsync(true), main.ReportError, () => CanScan);
        Open = new RelayCommand(() => _main.Shell.OpenFolder(Selected!.Directory),
            () => CanScan && Selected is { Status: not ("unavailable" or "identity-conflict") });
        Defer = new RelayCommand(() => { Selected = null; Message = "Deferred. Refresh to inspect the take again."; },
            () => Selected is not null);
    }

    public AsyncCommand Refresh { get; }
    public AsyncCommand Inspect { get; }
    public RelayCommand Open { get; }
    public RelayCommand Defer { get; }
    private bool CanScan => _supported && !_scanning && !_wasBusy && !_main.IsLost;
    public string Message { get => _message; private set => Set(ref _message, value); }
    public IReadOnlyList<RecoveryTake> Takes { get => _takes; private set => Set(ref _takes, value); }
    public RecoveryTake? Selected
    {
        get => _selected;
        set
        {
            if (!Set(ref _selected, value)) return;
            Raise(nameof(Details));
            Open.NotifyCanExecuteChanged();
            Defer.NotifyCanExecuteChanged();
        }
    }

    public string Details => Selected is not { } take ? "" :
        $"{take.Directory}\n{take.Files?.Length ?? 0} ISO files found. " +
        (take.LastEventMs is long at ? $"Last event at {Format.Clock(at)}. " : "") +
        (take.Warning is { } warning ? $"Journal warning ({warning}). " : "") +
        (take.TemporaryManifest ? "Manifest replacement interrupted. " : "") +
        (take.Status == "unavailable" ? "Reconnect the original drive and refresh." :
         take.Status == "identity-conflict" ? "Take IDs disagree. Inspect the original separately." :
         "Media unverified. Any loss is unknown.");

    public void Apply(EdgeState state)
    {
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
        if (_supported && !_wasBusy && (!_checked || released))
        {
            _checked = true;
            Refresh.Execute(null);
        }
        NotifyCommands();
    }

    private void NotifyCommands()
    {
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
                (report.Rejected > 0 ? $"{report.Rejected} inaccessible or unsupported. " : "") +
                (report.Truncated ? "Partial list. Choose a take folder." : "");
            Selected = Takes.FirstOrDefault();
            if (count > 0 && !choose) _main.ShowToast("Check Recovery in Record for interrupted or unverified takes.");
        }
        finally
        {
            _scanning = false;
            NotifyCommands();
        }
    }
}

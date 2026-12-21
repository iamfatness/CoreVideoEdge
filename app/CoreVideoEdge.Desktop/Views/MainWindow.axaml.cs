using System.Runtime.InteropServices;
using Avalonia.Controls;
using Avalonia.Interactivity;
using Avalonia.Threading;
using CoreVideoEdge.Desktop.ViewModels;

namespace CoreVideoEdge.Desktop.Views;

public partial class MainWindow : Window
{
    private readonly DispatcherTimer _tick;
    private readonly DispatcherTimer _preview;
    private bool _closeConfirmed;

    public MainWindow()
    {
        InitializeComponent();
        if (ReducedMotion()) Classes.Add("reduced");

        // Elapsed counters, staleness and disk: 4 Hz.
        _tick = new DispatcherTimer(TimeSpan.FromMilliseconds(250), DispatcherPriority.Background, (_, _) => Vm?.Tick());
        // Preview frames: at most 15 fps per tile, only while the Monitor is shown.
        _preview = new DispatcherTimer(TimeSpan.FromMilliseconds(66), DispatcherPriority.Render, (_, _) =>
        {
            if (Vm is { IsMonitor: true } vm) vm.Monitor.PollPreviews();
        });
        Opened += (_, _) => { _tick.Start(); _preview.Start(); };
        SizeChanged += (_, e) => { if (Vm is { } vm) vm.CompactHeader = e.NewSize.Width < 1200; };
        DataContextChanged += (_, _) => { if (Vm is { } vm) vm.CompactHeader = Width < 1200; };

        DetailsButton.Click += (_, _) => SavingDetails.IsVisible = !SavingDetails.IsVisible;
        WaitButton.Click += (_, _) =>
        {
            SavingRisk.IsVisible = ForceButton.IsVisible = false;
            SavingDetails.IsVisible = false;
            EmergencyButton.IsVisible = _slow;
        };
        EmergencyButton.Click += (_, _) =>
        {
            EmergencyButton.IsVisible = false;
            SavingDetails.IsVisible = SavingRisk.IsVisible = ForceButton.IsVisible = true;
            WaitButton.Focus();
        };
        ForceButton.Click += (_, _) =>
        {
            _forced = EmergencyExit?.Invoke() == true;
            ForceButton.IsVisible = SavingRisk.IsVisible = false;
            SavingStatus.Text = _forced ? "Emergency exit requested. Recording status unknown."
                : "Exit could not be confirmed. Waiting for the node.";
        };
        DoneButton.Click += (_, _) => { _finished = true; Close(); };
        KeepRecordingButton.Click += (_, _) => CloseConfirm.IsVisible = false;
        StopAndCloseButton.Click += (_, _) =>
        {
            CloseConfirm.IsVisible = false;
            _closeConfirmed = true;
            Close();
        };
    }

    private MainViewModel? Vm => DataContext as MainViewModel;

    // Set by the app: stops the node (finalizes files) before the window goes.
    public Func<Task<EdgeState?>>? ShutdownNode { get; set; }
    public Func<bool>? EmergencyExit { get; set; }
    public bool ShuttingDown { get; private set; }
    private bool _finished, _slow, _forced;

    public void ShowProgress(EdgeState? state)
    {
        if (!ShuttingDown || _finished || DoneButton.IsVisible || state is null) return;
        var closed = state.Streams.Count(s => s.State == "finalized");
        SavingStatus.Text = state.RecordingBusy
            ? $"{closed} of {state.Streams.Count} files finalized. {state.RecordingWarning ?? "Waiting for the node."}"
            : "Waiting for the node to exit.";
        var files = state.Streams.Select(s => $"S{s.Slot} · {s.State} · {s.Path}");
        SavingFiles.Text = state.Streams.Count > 0 ? string.Join(Environment.NewLine, files)
            : $"Files not yet confirmed. Check {state.SessionDir ?? state.RecordFolder}";
    }

    protected override async void OnClosing(WindowClosingEventArgs e)
    {
        base.OnClosing(e);
        if (_finished) return;
        if (ShuttingDown) { e.Cancel = true; return; }
        var active = Vm?.Record.Locked == true;
        if (active && !_closeConfirmed)
        {
            e.Cancel = true;
            CloseConfirm.IsVisible = true;
            KeepRecordingButton.Focus();
            return;
        }
        if (ShutdownNode is not { } shutdown) return;
        e.Cancel = true;
        ShuttingDown = true;
        Workspace.IsEnabled = false;
        Saving.IsVisible = true;
        _tick.Stop();
        _preview.Stop();
        ShowProgress(Vm?.State);
        var task = shutdown();
        if (await Task.WhenAny(task, Task.Delay(TimeSpan.FromSeconds(5))) != task)
        {
            _slow = EmergencyButton.IsVisible = true;
            SavingStatus.Text = "Still waiting for the node. Check file details before an emergency exit.";
        }
        EdgeState? final = null;
        try { final = await task; }
        catch (Exception) { active = true; }
        ShowProgress(final);
        if (_forced || (active && (final is null || final.RecordingBusy || final.RecordingPhase != "closed"
            || final.RecordingWarning is not null || final.Streams.Any(s => s.Warning is not null))))
        {
            SavingTitle.Text = _forced || final is null || final.RecordingBusy || final.RecordingPhase is null
                ? "Recording status unknown" : "Review the recording";
            SavingStatus.Text = final?.RecordingWarning ?? "Check each file before handoff. Keep the originals.";
            SavingDetails.IsVisible = DoneButton.IsVisible = true;
            WaitButton.IsVisible = DetailsButton.IsVisible = SavingRisk.IsVisible = false;
            ForceButton.IsVisible = EmergencyButton.IsVisible = false;
            DoneButton.Focus();
            return;
        }
        _finished = true;
        Close();
    }

    // Windows: SPI_GETCLIENTAREAANIMATION. macOS (TODO when the Mac build lands):
    // NSWorkspace.accessibilityDisplayShouldReduceMotion.
    private static bool ReducedMotion()
    {
        if (Environment.GetEnvironmentVariable("COREVIDEO_EDGE_REDUCED_MOTION") == "1") return true;
        if (!OperatingSystem.IsWindows()) return false;
        try
        {
            var enabled = 1;
            return SystemParametersInfo(0x1042, 0, ref enabled, 0) && enabled == 0;
        }
        catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException)
        {
            return false;
        }
    }

    [DllImport("user32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SystemParametersInfo(uint action, uint param, ref int value, uint winIni);
}

using System.Globalization;

namespace CoreVideoEdge.Desktop.ViewModels;

public sealed partial class RecordViewModel
{
    private const long GiB = 1L << 30;
    private const long MaxExact = (1L << 53) - 1;
    private string _minutes = "", _reserve = "";
    private string? _planError;
    private bool _initializedPlan;
    private bool _checking;
    public Action<long, long>? SavePlan { get; set; }
    public AsyncCommand CheckStorageCommand { get; private set; } = null!;
    public AsyncCommand RehearseStorageCommand { get; private set; } = null!;
    public bool SupportsSustained => SupportsPlan && S?.SustainedStorage == true;
    public bool SupportsPlan => S?.Plan is not null;
    public bool PlanLocked => Locked || _checking;
    public string Minutes
    {
        get => _minutes;
        set { if (Set(ref _minutes, value)) PlanEdited(); }
    }
    public string ReserveGiB
    {
        get => _reserve;
        set { if (Set(ref _reserve, value)) PlanEdited(); }
    }

    private void PlanEdited()
    {
        _planError = null;
        RaiseAll();
    }

    private void ApplyPlan(EdgeState state)
    {
        if (state.Plan is not { } plan) { _initializedPlan = false; return; }
        if (_initializedPlan) return;
        _initializedPlan = true;
        _minutes = !plan.Valid ? "Invalid" : plan.PlannedMinutes == 0 ? "" :
            plan.PlannedMinutes.ToString(CultureInfo.InvariantCulture);
        _reserve = plan.ReserveBytes == 0 ? "" :
            ((decimal)plan.ReserveBytes / GiB).ToString(CultureInfo.InvariantCulture);
        Raise(nameof(Minutes));
        Raise(nameof(ReserveGiB));
    }

    private bool TryReadPlan(out long plannedMinutes, out long reserveBytes)
    {
        plannedMinutes = reserveBytes = 0;
        if (!string.IsNullOrWhiteSpace(_minutes) &&
            (!long.TryParse(_minutes.Trim(), NumberStyles.None, CultureInfo.InvariantCulture, out plannedMinutes)
             || plannedMinutes > MaxExact)) return false;
        if (string.IsNullOrWhiteSpace(_reserve)) return true;
        if (!decimal.TryParse(_reserve.Trim(), NumberStyles.AllowDecimalPoint, CultureInfo.InvariantCulture,
                out var reserve) || reserve > (decimal)MaxExact / GiB) return false;
        reserveBytes = (long)decimal.Ceiling(reserve * GiB);
        return reserveBytes <= MaxExact;
    }

    private StorageReport? CurrentCheck(long minutes, long reserve)
    {
        var report = S?.Preflight;
        return report is not null && report.ConfigurationRevision == S?.Plan?.ConfigurationRevision &&
            report.PlannedMinutes == minutes && report.RequestedReserveBytes == reserve ? report : null;
    }

    public string PlanSummary
    {
        get
        {
            if (!SupportsPlan) return "Duration unchecked. Storage plans require a compatible node.";
            if (!TryReadPlan(out var minutes, out var reserve))
                return "Use whole minutes and a nonnegative reserve in GiB.";
            if (Recording)
            {
                if (S?.RemainingSeconds is not long remaining || S.ReserveBytes is not long bytes)
                    return "Usable recording time unavailable.";
                var rate = S.ObservedBytesPerSecond is long observed
                    ? $"Observed {observed / 1e6:F1} MB/s." : "Using configured rate.";
                return (minutes == 0 ? "Duration unchecked. " : "") + $"{remaining / 60} usable min · {bytes / (double)GiB:F2} GiB reserve. {rate}";
            }
            if (_checking) return "Checking storage…";
            if (_planError is not null) return _planError;
            if (CurrentCheck(minutes, reserve) is not { } report)
                return minutes == 0 ? "Duration unchecked." : "Check storage for this plan.";
            var summary = report.RequiredBytes is long required && report.RemainingSeconds is long seconds
                ? $"{required / 1e9:F2} GB required · {seconds / 60} usable min.\n" : "";
            return summary + string.Join("\n", report.Checks.Select(c => $"{c.Evidence} {c.Action}"));
        }
    }

    private async Task CheckStorageAsync(bool sustained)
    {
        if (!TryReadPlan(out var plannedMinutes, out var reserveBytes)) return;
        _checking = true;
        _planError = null;
        RaiseAll();
        try
        {
            var reply = await _main.SendAsync("record-preflight", new { mode = sustained ? "rehearsal" : "quick", plannedMinutes, reserveBytes });
            if (reply.Ok) SavePlan?.Invoke(plannedMinutes, reserveBytes);
            else _planError = reply.Error ?? "Storage check failed.";
        }
        finally
        {
            _checking = false;
            RaiseAll();
        }
    }
}

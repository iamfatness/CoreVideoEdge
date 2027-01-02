using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoEdge.Desktop.Services;
using CoreVideoEdge.Desktop.ViewModels;
using Xunit;

namespace CoreVideoEdge.Tests;

// What JSON each operator action sends to the node, and that the UI only
// reflects what the node's state confirms.
public sealed class ViewModelCommandTests
{
    [Fact]
    public async Task HeldGuestNeedsCurrentChoiceAndExplicitApproval()
    {
        const string json = """
            {"phase":"in-meeting","rawMedia":{"active":true},"capabilities":{"confirmRebind":1},"rosterRevision":"41",
             "participants":[{"id":3,"name":"Lee"},{"id":4,"name":"Lee"},{"id":5,"slot":2},{"id":6,"self":true}],
             "subscriptions":[{"slot":1,"name":"Lee","present":false,"iso":true,"gapMs":6100,
                               "gapReason":"guest-left","confirmationRequired":true}],
             "recording":{"active":true,"takeId":"A"}}
            """;
        var (vm, node, _) = Make(json);
        var held = Assert.Single(vm.Routing.HeldSlots);
        Assert.False(held.CanFree);
        Assert.False(held.ConfirmCommand.CanExecute(null));
        Assert.Equal(2, held.Choices.Count);
        held.Candidate = held.Choices[0];
        held.CancelCommand.Execute(null);
        Assert.Null(held.Candidate);
        held.Candidate = held.Choices[1];
        vm.Apply(EdgeState.Parse(json.Replace("6100", "7100")));
        Assert.Contains("7s", held.Gap);
        Assert.True(held.ConfirmCommand.CanExecute(null));
        vm.Apply(EdgeState.Parse(json.Replace("41", "42")));
        await held.ConfirmCommand.ExecuteAsync();
        Assert.Empty(node.Sent);
        var current = Assert.Single(vm.Routing.HeldSlots);
        Assert.Null(current.Candidate);
        current.Candidate = current.Choices[1];
        await current.ConfirmCommand.ExecuteAsync();
        Assert.Equal("""{"cmd":"confirm-rebind","takeId":"A","slot":1,"rosterRevision":"42","candidateId":4}""", Assert.Single(node.Sent));
        vm.Apply(EdgeState.Parse(json.Replace("confirmRebind", "legacy")));
        Assert.False(Assert.Single(vm.Routing.HeldSlots).ShowConfirmation);
    }

    [Fact]
    public async Task OpeningCanBeCancelledAndSavingLocksOutAnotherStart()
    {
        var (vm, node, _) = Make("""{"recording":{"active":false,"phase":"opening","takeId":"A"}}""");
        Assert.True(vm.Record.Locked);
        Assert.True(vm.Record.Opening);
        Assert.False(vm.Record.PrimaryEnabled);
        Assert.Equal("A", vm.State!.TakeId);
        await vm.Record.StopAsync();
        Assert.Contains("""{"cmd":"record-stop","expectedTakeId":"A"}""", node.Sent);
        vm.Apply(EdgeState.Parse("""{"recording":{"active":false,"phase":"stopping","busy":true}}"""));
        Assert.True(vm.Record.Locked);
        Assert.False(vm.Record.PrimaryEnabled);
        vm.Apply(EdgeState.Parse("""{"recording":{"active":false,"phase":"incomplete"}}"""));
        Assert.False(vm.Record.Locked);
    }

    [Fact]
    public void LegacyActiveStateAndControlLossRemainConservative()
    {
        var (vm, _, _) = Make("""{"recording":{"active":true}}""");
        Assert.True(vm.Record.Locked);
        Assert.True(vm.Record.PrimaryEnabled);
        vm.NodeExited("Lost the node.");
        Assert.False(vm.Record.PrimaryEnabled);
        Assert.Contains("unknown", vm.Record.PrimaryText);
    }

    [Fact]
    public void RecordingReportsWriterStallsSeparatelyFromSourceAndProbeLoss()
    {
        var state = EdgeState.Parse("""
            {"recording":{"active":true,"phase":"recording","streams":[
              {"slot":2,"index":1,"state":"recording","writerHeartbeatMs":5100,
               "observedBytes":4096,"msSinceGrowth":4000,"msSinceVideo":10}
            ]}}
            """);
        var stream = Assert.Single(state.Streams);
        var row = new IsoRowViewModel(2);
        row.ApplyStream(stream, null);
        Assert.Equal("WRITER STALLED", row.Tag);
        Assert.Contains("Encoder unknown", row.MediaDetail);
        row.ApplyStream(stream with { Width = 1280, Height = 720, Encoder = "software", EncoderBacklogPeak = 32,
            AudioLostPackets = 1, SilenceSamples = 48000 }, null);
        Assert.Contains("1280×720", row.MediaDetail);
        Assert.Contains("software", row.AccessibleName);
        Assert.Contains("Peak queue 32", row.MediaDetail);
        Assert.Contains("Lost audio packets 1", row.MediaDetail);
        Assert.Contains("Inserted silence", row.MediaDetail);
        Assert.Contains("observed", row.Size);
        Assert.Null(stream.Bytes);
        row.ApplyStream(stream with { WriterHeartbeatMs = 10, MsSinceVideo = 4200 }, null);
        Assert.Equal("INPUT STALLED", row.Tag);
        row.ApplyStream(stream with { WriterHeartbeatMs = 10, ProbeFailed = true }, null);
        Assert.Equal("Unknown", row.Size);
        Assert.Equal("REC", row.Tag);
        row.ApplyArmed(new(2, 7, "Guest", true, true, false), null);
        Assert.Contains("Requested 1080p", row.MediaDetail);
        Assert.Contains("Receiving unavailable", row.MediaDetail);
        Assert.DoesNotContain("software", row.MediaDetail);
    }

    [Fact]
    public async Task DiscoveryWaitsForReleaseAndNeverEquatesJournalWithVerifiedMedia()
    {
        var (vm, node, _) = Make("{}");
        var recovery = vm.Record.Recovery;
        Assert.False(recovery.Refresh.CanExecute(null));
        node.Reply = _ => new(true, null, new RecoveryListing([
            new RecoveryTake(@"D:\Take", "incomplete", "A", ["ISO-01-Test.mp4"], 15000, "torn-tail", false)
        ], 1, 0, false));
        vm.Apply(EdgeState.Parse("""{"capabilities":{"recoveryCatalog":1},"recording":{"busy":true,"phase":"incomplete"}}"""));
        Assert.Empty(node.Sent);
        var released = EdgeState.Parse("""{"capabilities":{"recoveryCatalog":1}}""");
        vm.Apply(released);
        vm.Apply(released);
        Assert.Equal("""{"cmd":"list-recovery"}""", Assert.Single(node.Sent));
        Assert.Contains("torn-tail", recovery.Details);
        Assert.Contains("unverified", recovery.Details);
        Assert.Contains("1 in use", recovery.Message);
        Assert.Contains("Refresh after the writers close", recovery.Message);
        recovery.Defer.Execute(null);
        Assert.Null(recovery.Selected);
        Assert.Single(node.Sent);
        await recovery.Refresh.ExecuteAsync();
        Assert.NotNull(recovery.Selected);
        Assert.Equal(2, node.Sent.Count);
    }

    [Fact]
    public async Task MarkerIsBoundToTheActiveTakeAndUsesTheNodeOffset()
    {
        var (vm, node, _) = Make("""{"capabilities":{"markers":1},"recording":{"phase":"recording","active":true,"takeId":"A"}}""");
        node.Reply = _ => new(true, null, ElapsedMs: 12500);
        vm.Record.MarkerLabel = "Slate 2";
        await vm.Record.MarkCommand.ExecuteAsync();
        Assert.Equal("""{"cmd":"mark-take","takeId":"A","label":"Slate 2"}""", Assert.Single(node.Sent));
        Assert.Contains("queued", vm.Record.MarkerStatus);
        vm.Apply(EdgeState.Parse("""{"recording":{"phase":"stopping","active":true,"takeId":"A"}}"""));
        Assert.False(vm.Record.CanMark);
        vm.Apply(EdgeState.Parse("""{"recording":{"active":true,"takeId":"B"}}"""));
        Assert.Empty(vm.Record.MarkerStatus);
        Assert.False(vm.Record.CanMark);
    }

    [Fact]
    public async Task BackupRequiresClosedTakeCurrentNodeAndDestination()
    {
        var (vm, node, _) = Make();
        var recovery = vm.Record.Recovery;
        node.Reply = _ => new(true, null, new RecoveryListing([
            new RecoveryTake(@"D:\Source", "closed", "A", ["ISO-01-A.mp4"], 2000, null, false)
        ], 0, 0, false));
        var state = EdgeState.Parse("""{"capabilities":{"recoveryCatalog":1,"mediaJobs":1}}""");
        vm.Apply(state);
        recovery.Selected = Assert.Single(recovery.Takes);
        Assert.False(recovery.Backup.CanExecute(null));
        vm.Apply(state with { Backup = true });
        await recovery.Backup.ExecuteAsync();
        Assert.Single(node.Sent);
        ((FakeShell)vm.Shell).Picked = @"E:\Copy";
        await recovery.Backup.ExecuteAsync();
        Assert.Equal("""{"cmd":"backup-take","takeId":"A","destination":"E:\\Copy"}""", node.Sent.Last());
    }

    [Fact]
    public async Task VerifyUsesTheCatalogIdAndTracksASeparateJob()
    {
        var (vm, node, _) = Make();
        var recovery = vm.Record.Recovery;
        node.Reply = cmd => cmd == "list-recovery"
            ? new(true, null, new RecoveryListing([
                new RecoveryTake(@"D:\Source", "incomplete", "A", ["ISO-01-Test.mp4"], null, null, false)
              ], 0, 0, false))
            : new(true, null, JobId: "job-1");
        vm.Apply(EdgeState.Parse("""{"capabilities":{"recoveryCatalog":1,"mediaJobs":1}}"""));
        await recovery.Verify.ExecuteAsync();
        Assert.Equal("""{"cmd":"verify-take","takeId":"A"}""", node.Sent.Last());
        Assert.False(recovery.Refresh.CanExecute(null));
        await recovery.CancelJob.ExecuteAsync();
        Assert.Equal("""{"cmd":"cancel-job","jobId":"job-1"}""", node.Sent.Last());
        Assert.True(recovery.JobRunning);
        vm.Apply(EdgeState.Parse("""
            {"capabilities":{"recoveryCatalog":1,"mediaJobs":1},
            "mediaJob":{"jobId":"job-1","takeId":"A","operation":"verify-take","status":"partial",
              "files":[{"file":"ISO-01-Test.mp4","status":"partial",
                         "source":{"status":"partial","tracks":[{"decoded":true,"frames":8,
                                "endpointUs":250000,"format":{"codec_type":"video"}}]}}]}}
            """));
        Assert.False(recovery.JobRunning);
        Assert.True(recovery.Verify.CanExecute(null));
        Assert.Contains("video", recovery.JobText);
        Assert.Contains("partial", recovery.JobText);
        Assert.False(recovery.HasCopy);
    }

    private static (MainViewModel Vm, RecordingNode Node, EdgeState Done) RecoveryCase()
    {
        var (vm, node, _) = Make();
        node.Reply = cmd => cmd == "list-recovery"
            ? new(true, null, new RecoveryListing([
                new RecoveryTake(@"D:\Source", "incomplete", "A", ["ISO-01-Test.mp4"], null, null, false)
              ], 0, 0, false))
            : new(true, null, JobId: "job-1");
        ((FakeShell)vm.Shell).Picked = @"E:\Copy";
        vm.Apply(EdgeState.Parse("""{"capabilities":{"recoveryCatalog":1,"mediaJobs":1}}"""));
        return (vm, node, EdgeState.Parse("""
            {"capabilities":{"recoveryCatalog":1,"mediaJobs":1},
            "mediaJob":{"jobId":"job-1","takeId":"A","operation":"recover-copy","status":"verified",
              "destination":"E:\\Copy","files":[{"file":"ISO-01-Test.mp4","status":"verified",
              "source":{"status":"partial","tracks":[
                {"decoded":false,"frames":8,"endpointUs":250000,"format":{"codec_type":"video"},"failure":"deadline"},
                {"decoded":false,"frames":0,"format":{"codec_type":"audio"},"failure":"PRIVATE-CANARY"}]},
              "copy":{"status":"verified","tracks":[
                {"decoded":true,"frames":8,"endpointUs":250000,"format":{"codec_type":"video"}},
                {"decoded":true,"frames":8,"endpointUs":250000,"format":{"codec_type":"audio"}}]}}]}}
            """));
    }

    [Fact]
    public async Task EarlyRecoveryResultSeparatesOriginalFromDecodedCopy()
    {
        var (vm, node, done) = RecoveryCase();
        var recovery = vm.Record.Recovery;
        node.Reply = _ => { vm.Apply(done); return new(true, null, JobId: "job-1"); };
        await recovery.Recover.ExecuteAsync();
        Assert.False(recovery.JobRunning);
        Assert.True(recovery.HasCopy);
        Assert.Contains("Recovery copy decoded", recovery.Details);
        Assert.Contains("loss is unknown", recovery.Details);
        Assert.Contains("Original video", recovery.JobText);
        Assert.Contains("partial", recovery.JobText);
        Assert.Contains("deadline", recovery.JobText);
        Assert.DoesNotContain("PRIVATE-CANARY", recovery.JobText);
        Assert.Contains("Copy video", recovery.JobText);
    }

    [Fact]
    public async Task CatalogRefreshDiscardsCachedResultEvenWithIdenticalTakeId()
    {
        var (vm, node, done) = RecoveryCase();
        var recovery = vm.Record.Recovery;
        await recovery.Recover.ExecuteAsync();
        vm.Apply(done);
        Assert.True(recovery.HasCopy);
        var different = recovery.Selected! with { Directory = @"D:\Different" };
        node.Reply = _ => new(true, null, new RecoveryListing([different], 0, 0, false));
        await recovery.Refresh.ExecuteAsync();
        vm.Apply(done);
        Assert.Equal(@"D:\Different", recovery.Selected?.Directory);
        Assert.Empty(recovery.JobText);
        Assert.False(recovery.HasCopy);
        Assert.Contains("unverified", recovery.Details);
    }

    [Fact]
    public async Task RejectedRetryCannotReviveAnEarlierSuccess()
    {
        var (vm, node, done) = RecoveryCase();
        var recovery = vm.Record.Recovery;
        await recovery.Recover.ExecuteAsync();
        vm.Apply(done);
        Assert.True(recovery.HasCopy);
        node.Reply = _ => new(false, "Source unavailable");
        await recovery.Verify.ExecuteAsync();
        vm.Apply(done);
        Assert.Equal("Source unavailable", recovery.Message);
        Assert.Empty(recovery.JobText);
        Assert.Contains("unverified", recovery.Details);
        Assert.False(recovery.OpenCopy.CanExecute(null));
    }

    [Fact]
    public async Task VerificationWaitsForMatchingOperationAndJob()
    {
        var (vm, node, done) = RecoveryCase();
        var recovery = vm.Record.Recovery;
        node.Reply = _ => new(true, null, JobId: "job-2");
        await recovery.Verify.ExecuteAsync();
        vm.Apply(done);
        vm.Apply(done with { MediaJob = done.MediaJob! with { JobId = "job-2" } });
        Assert.True(recovery.JobRunning);
        Assert.False(recovery.HasCopy);
        var verify = new MediaJobState("job-2", "A", "verify-take", "verified", "", null, null,
            [new("ISO-01-Test.mp4", "verified", done.MediaJob.Files[0].Copy, null)]);
        vm.Apply(done with { MediaJob = verify });
        Assert.False(recovery.JobRunning);
        Assert.Contains("Original tracks decoded", recovery.Details);
        Assert.Contains("loss is unknown", recovery.Details);
    }

    [Fact]
    public async Task UnmatchedActiveJobCanBeCancelledWithoutAttributingItsResult()
    {
        var (vm, node, done) = RecoveryCase();
        var recovery = vm.Record.Recovery;
        vm.Apply(done with { MediaJob = done.MediaJob! with { Status = "checking-copy" } });
        Assert.False(recovery.Refresh.CanExecute(null));
        await recovery.CancelJob.ExecuteAsync();
        Assert.Equal("""{"cmd":"cancel-job","jobId":"job-1"}""", node.Sent.Last());
        vm.Apply(done);
        Assert.False(recovery.JobRunning);
        Assert.False(recovery.HasCopy);
        Assert.Empty(recovery.JobText);
        Assert.Contains("unverified", recovery.Details);
    }

    [Fact]
    public async Task PlanUsesWholeMinutesBinaryReserveAndTheCurrentRevision()
    {
        const string settings = """
            "capabilities":{"storagePlan":1},"storagePlan":{"configurationRevision":"9","valid":true,
            "plannedMinutes":120,"reserveBytes":3221225472},"preflight":{"configurationRevision":"9",
            "fits":true,"plannedMinutes":120,"requestedReserveBytes":3221225472,"requiredBytes":165875483648,
            "remainingSeconds":9000,"checks":[]},
            """;
        var (vm, node, _) = Make(InMeeting.Insert(1, settings));
        Assert.False(vm.Record.RehearseStorageCommand.CanExecute(null));
        vm.Apply(EdgeState.Parse(InMeeting.Insert(1, settings)) with { SustainedStorage = true });
        await vm.Record.RehearseStorageCommand.ExecuteAsync();
        Assert.Equal("""{"cmd":"record-preflight","mode":"rehearsal","plannedMinutes":120,"reserveBytes":3221225472}""", node.Sent.Last());
        Assert.Equal("120", vm.Record.Minutes);
        Assert.Equal("3", vm.Record.ReserveGiB);
        Assert.Contains("150 usable min", vm.Record.PlanSummary);
        await vm.Record.StartAsync();
        Assert.Equal("""{"cmd":"record-start","plannedMinutes":120,"reserveBytes":3221225472,"configurationRevision":"9"}""", node.Sent.Last());
        vm.Record.Minutes = "1.2";
        Assert.False(vm.Record.PrimaryEnabled);
        vm.Record.Minutes = "90";
        vm.Record.ReserveGiB = "2.5";
        Assert.DoesNotContain("150 usable min", vm.Record.PlanSummary);
        await vm.Record.CheckStorageCommand.ExecuteAsync();
        Assert.Equal("""{"cmd":"record-preflight","mode":"quick","plannedMinutes":90,"reserveBytes":2684354560}""", node.Sent.Last());
        await vm.Record.StartAsync();
        Assert.Equal("""{"cmd":"record-start","plannedMinutes":90,"reserveBytes":2684354560}""", node.Sent.Last());
    }

    [Fact]
    public void MultipleWarningsAndMissingCapacityRemainVisible()
    {
        var (vm, _, _) = Make("""
            {"capabilities":{"storagePlan":1},"storagePlan":{"valid":true},"recording":{"active":true,
            "warnings":["journal delayed","urgent disk warning"]}}
            """);
        Assert.Contains("unavailable", vm.Record.PlanSummary);
        Assert.Contains("journal delayed", vm.Record.RecordingWarning);
        Assert.Contains("urgent disk warning", vm.Record.RecordingWarning);
        Assert.True(vm.Record.PlanLocked);
    }

    // Serializes exactly like EdgeNodeClient.SendAsync (minus the id).
    private sealed class RecordingNode : INodeChannel
    {
        public List<string> Sent { get; } = new();
        public Func<string, EdgeCommandResult> Reply { get; set; } = _ => new EdgeCommandResult(true, null);

        public Task<EdgeCommandResult> SendAsync(string cmd, object? fields = null)
        {
            var node = fields is null ? new JsonObject() : JsonSerializer.SerializeToNode(fields)!.AsObject();
            node["cmd"] = cmd;
            var ordered = new JsonObject { ["cmd"] = cmd };
            foreach (var (k, v) in node) if (k != "cmd") ordered[k] = v?.DeepClone();
            Sent.Add(ordered.ToJsonString());
            return Task.FromResult(Reply(cmd));
        }
    }

    private sealed class FakeShell : IShellServices
    {
        public string? Picked { get; set; }
        public Task<string?> PickFolderAsync(string? start) => Task.FromResult(Picked);
        public void OpenFolder(string path) { }
        public long? FreeBytes(string path) => null;
        public string? VolumeName(string path) => null;
    }

    private static (MainViewModel Vm, RecordingNode Node, FixedClock Clock) Make(string? state = null)
    {
        var node = new RecordingNode();
        var clock = new FixedClock(TimeSpan.FromSeconds(100));
        var vm = new MainViewModel(node, null, new FakeShell(), clock, new AppOptions { JoinWithoutSignIn = true });
        if (state is not null) vm.Apply(EdgeState.Parse(state));
        return (vm, node, clock);
    }

    private const string InMeeting = """
        {"type":"state","phase":"in-meeting","engineKind":"fake","engineOn":true,"maxSubscriptions":8,"meetingId":"81234567890",
         "recordFolder":"D:\\EdgeISO","recordFormat":{"width":1920,"height":1080,"fps":0},"rawMedia":{"active":true,"reason":"fake"},
         "participants":[{"id":101,"name":"Ann","videoOn":true,"slot":1,"iso":true,
                           "received":{"width":1920,"height":1080,"msSinceFrame":20,"receiving":true}},
                         {"id":102,"name":"Bo","videoOn":true},
                         {"id":103,"name":"Cy","videoOn":false},
                         {"id":100,"name":"Edge","videoOn":false,"self":true}],
         "subscriptions":[{"slot":1,"participantId":101,"name":"Ann","present":true,"iso":true,"fromConfig":false}],
         "feeds":{"mode":"off","slots":[]},
         "recording":{"active":false,"streams":[]}}
        """;

    private static string Recording => InMeeting.Replace("\"recording\":{\"active\":false,\"streams\":[]}",
        "\"recording\":{\"active\":true,\"elapsedMs\":5000,\"streams\":[{\"index\":1,\"slot\":1,\"name\":\"Ann\",\"participantId\":101,\"path\":\"D:\\\\EdgeISO\\\\x\\\\ISO-01-Ann.mp4\",\"state\":\"recording\",\"videoFrames\":150,\"videoLost\":0,\"audioSamples\":240000,\"silenceSamples\":0,\"audioLostPackets\":0}]}");

    [Fact]
    public void AFinalizedFileWithLossPromptsReview()
    {
        var (vm, _, _) = Make(Recording);
        vm.Apply(EdgeState.Parse("""
            {"type":"state","phase":"in-meeting","recording":{"active":false,"streams":[
              {"index":1,"slot":1,"name":"Ann","state":"finalized","warning":"Media loss"}]}}
            """));
        Assert.Contains("warnings", vm.Toast);
    }

    [Fact]
    public void RoomMoveBlocksStartAndRoutingWarningsReachTheOperator()
    {
        var (vm, _, _) = Make(InMeeting.Replace("\"engineOn\":true", "\"engineOn\":true,\"movingRooms\":true,\"configWarning\":\"Duplicate name\""));
        Assert.Contains("room move", vm.Record.StartBlockedReason);
        Assert.Contains(vm.BannerItems, b => b.Problem == "Duplicate name");
    }

    [Fact]
    public async Task EngineToggleSendsTheOppositeOfTheNodeState()
    {
        var (vm, node, _) = Make(InMeeting);
        await vm.Connect.ToggleEngineCommand.ExecuteAsync();
        Assert.Equal("""{"cmd":"engine","on":false}""", node.Sent.Single());
        Assert.True(vm.Connect.EnginePending);                // until the state confirms

        vm.Apply(EdgeState.Parse(InMeeting.Replace("\"engineOn\":true", "\"engineOn\":false")));
        Assert.False(vm.Connect.EnginePending);
        Assert.Equal(EngineVisual.Off, vm.Connect.EngineVisual);
        await vm.Connect.ToggleEngineCommand.ExecuteAsync();
        Assert.Equal("""{"cmd":"engine","on":true}""", node.Sent[1]);
    }

    [Fact]
    public void EngineStatesFollowTheNode()
    {
        var (vm, _, _) = Make(InMeeting);
        Assert.Equal(EngineVisual.On, vm.Connect.EngineVisual);
        vm.Apply(EdgeState.Parse(InMeeting.Replace("\"rawMedia\":{\"active\":true,\"reason\":\"fake\"},", "")));
        Assert.Equal(EngineVisual.Requesting, vm.Connect.EngineVisual);   // on, nothing granted yet
        vm.Apply(EdgeState.Parse(InMeeting.Replace("\"phase\":\"in-meeting\"", "\"phase\":\"in-meeting\",\"movingRooms\":true")));
        Assert.Equal(EngineVisual.Moving, vm.Connect.EngineVisual);
        vm.Apply(EdgeState.Parse("""{"type":"state","phase":"idle","engineOn":true}"""));
        Assert.Equal(EngineVisual.Standby, vm.Connect.EngineVisual);
        vm.Apply(EdgeState.Parse("""{"type":"state","phase":"idle"}"""));
        Assert.Equal(EngineVisual.Unknown, vm.Connect.EngineVisual);     // not reported: not "off"
    }

    [Fact]
    public async Task JoinSendsTheTrimmedLink()
    {
        var (vm, node, _) = Make("""{"type":"state","phase":"idle","engineOn":true,"maxSubscriptions":8}""");
        vm.Connect.MeetingLink = "  https://zoom.us/j/81234567890?pwd=abc ";
        await vm.Connect.JoinCommand.ExecuteAsync();
        Assert.Equal("""{"cmd":"join","meeting":"https://zoom.us/j/81234567890?pwd=abc","sdkJwt":null,"userZak":null,"endOtherMeeting":false}""",
            node.Sent.Single());
    }

    [Fact]
    public async Task JoinRefusalIsShownAtTheField()
    {
        var (vm, node, _) = Make("""{"type":"state","phase":"idle","engineOn":true}""");
        node.Reply = _ => new EdgeCommandResult(false, "Zoom rejected the meeting passcode. Use the full join link with its pwd=.");
        vm.Connect.MeetingLink = "81234567890";
        await vm.Connect.JoinCommand.ExecuteAsync();
        Assert.Equal("Zoom rejected the meeting passcode. Use the full join link with its pwd=.", vm.Connect.JoinError);
    }

    [Fact]
    public async Task LeaveWhileRecordingAsksFirst()
    {
        var (vm, node, _) = Make(Recording);
        await vm.Connect.LeaveCommand.ExecuteAsync();
        Assert.Empty(node.Sent);
        Assert.True(vm.Connect.ConfirmLeaveVisible);
        await vm.Connect.ConfirmLeaveCommand.ExecuteAsync();
        Assert.Equal("""{"cmd":"leave"}""", node.Sent.Single());
    }

    [Fact]
    public async Task SubscribeCellRoutesToThatSlotAndStaysPendingUntilConfirmed()
    {
        var (vm, node, _) = Make(InMeeting);
        var bo = vm.Routing.Rows.Single(r => r.Name == "Bo");
        var cell = bo.SubscribeCells[4];                       // the operator picks S5
        await vm.Routing.ToggleAsync(cell);
        Assert.Equal("""{"cmd":"subscribe","participantId":102,"on":true,"slot":5,"resolution":1080,"fps":0}""", node.Sent.Single());
        // The pending mark sits on the crosspoint that was picked, never "routed" yet.
        Assert.Equal(CellState.Pending, bo.SubscribeCells[4].State);
        Assert.DoesNotContain(bo.SubscribeCells, c => c.State == CellState.Routed);

        vm.Apply(EdgeState.Parse(InMeeting
            .Replace("{\"id\":102,\"name\":\"Bo\",\"videoOn\":true}", "{\"id\":102,\"name\":\"Bo\",\"videoOn\":true,\"slot\":5,\"iso\":false}")
            .Replace("\"subscriptions\":[", "\"subscriptions\":[{\"slot\":5,\"participantId\":102,\"name\":\"Bo\",\"present\":true,\"iso\":false,\"fromConfig\":false},")));
        Assert.Equal(CellState.Routed, bo.SubscribeCells[4].State);
        // The other crosspoints stay drawn (owner 2026-11-09): never hidden.
        Assert.DoesNotContain(bo.SubscribeCells, c => c.State == CellState.Hidden);
        Assert.Equal(CellState.Empty, bo.SubscribeCells[1].State);         // still live: a click moves Bo
    }

    [Fact]
    public void NoCrosspointIsEverHidden()
    {
        var (vm, _, _) = Make(InMeeting);
        foreach (var row in vm.Routing.Rows)
        {
            Assert.Equal(8, row.SubscribeCells.Count);
            Assert.DoesNotContain(row.SubscribeCells.Concat(row.IsoCells), c => !c.IsVisible);
        }
        var bo = vm.Routing.Rows.Single(r => r.Name == "Bo");
        Assert.Equal(CellState.Empty, bo.SubscribeCells[0].State);         // S1 carries Ann: a click replaces her
        Assert.Contains("Ann", bo.SubscribeCells[0].Tip);
        Assert.Equal(CellState.Empty, bo.SubscribeCells[7].State);
    }

    [Fact]
    public async Task FeedResolutionDefaultGoesWithNewRoutes()
    {
        var (vm, node, _) = Make(InMeeting);
        vm.Routing.DefaultResolution = 720;
        var bo = vm.Routing.Rows.Single(r => r.Name == "Bo");
        await vm.Routing.ToggleAsync(bo.SubscribeCells[1]);
        Assert.Equal("""{"cmd":"subscribe","participantId":102,"on":true,"slot":2,"resolution":720,"fps":0}""", node.Sent.Single());
    }

    [Fact]
    public async Task ChangingARoutedSlotsResolutionSendsSetResolution()
    {
        var (vm, node, _) = Make(InMeeting);
        var ann = vm.Routing.Rows.Single(r => r.Name == "Ann");
        Assert.Equal(1080, ann.Resolution);
        ann.Resolution = 720;
        await vm.Routing.LastResolutionSend!;
        Assert.Equal("""{"cmd":"set-resolution","slot":1,"resolution":720}""", node.Sent.Single());
        // A state line echoing the node's value never sends again.
        vm.Apply(EdgeState.Parse(InMeeting.Replace("\"fromConfig\":false}]", "\"fromConfig\":false,\"resolution\":720}]")));
        Assert.Equal(720, ann.Resolution);
        Assert.Single(node.Sent);
    }

    [Fact]
    public void DeliveredBelowRequestedIsSaidPlainly()
    {
        var (vm, _, _) = Make(InMeeting
            .Replace("\"received\":{\"width\":1920,\"height\":1080", "\"received\":{\"width\":1280,\"height\":720")
            .Replace("\"fromConfig\":false}]", "\"fromConfig\":false,\"resolution\":1080,\"zoom\":{\"granted\":1080}}]"));
        var ann = vm.Routing.Rows.Single(r => r.Name == "Ann");
        Assert.True(ann.OfferedBelowAsked);
        Assert.Contains("Zoom accepted 1080p", ann.OfferedTip);
        Assert.Contains("1280×720", ann.OfferedTip);
    }

    [Fact]
    public void AnSdkRefusalOf1080IsShownOnTheRow()
    {
        var (vm, _, _) = Make(InMeeting
            .Replace("\"fromConfig\":false}]", "\"fromConfig\":false,\"resolution\":1080,\"zoom\":{\"granted\":720,\"refused\":1080,\"refusedCode\":12}}]"));
        var ann = vm.Routing.Rows.Single(r => r.Name == "Ann");
        Assert.Contains("refused 1080p", ann.Detail);
        Assert.Contains("12", ann.Detail);
    }

    [Fact]
    public async Task RoutedCellUnsubscribes()
    {
        var (vm, node, _) = Make(InMeeting);
        var ann = vm.Routing.Rows.Single(r => r.Name == "Ann");
        Assert.Equal(CellState.Routed, ann.SubscribeCells[0].State);
        await vm.Routing.ToggleAsync(ann.SubscribeCells[0]);
        Assert.Equal("""{"cmd":"subscribe","participantId":101,"on":false}""", node.Sent.Single());
    }

    [Fact]
    public async Task RefusedSubscribeShowsTheNodesReason()
    {
        var (vm, node, _) = Make(InMeeting);
        node.Reply = _ => new EdgeCommandResult(false, "All 8 subscription slots are in use.");
        var bo = vm.Routing.Rows.Single(r => r.Name == "Bo");
        await vm.Routing.ToggleAsync(bo.SubscribeCells[1]);
        Assert.Equal("All 8 subscription slots are in use.", bo.Detail);
        Assert.True(bo.DetailIsError);
        Assert.Contains(bo.SubscribeCells, c => c.State == CellState.Failed);
    }

    [Fact]
    public async Task IsoCellSendsIsoForTheSlot()
    {
        var (vm, node, _) = Make(InMeeting);
        var ann = vm.Routing.Rows.Single(r => r.Name == "Ann");
        Assert.Equal(CellState.Armed, ann.IsoCells[0].State);
        // Every crosspoint stays drawn; only this guest's ISO column is live.
        Assert.All(ann.IsoCells.Skip(1), c => Assert.True(c.IsInteractive)); // a click routes Ann there
        await vm.Routing.ToggleAsync(ann.IsoCells[0]);
        Assert.Equal("""{"cmd":"iso","slot":1,"on":false}""", node.Sent.Single());
    }

    [Fact]
    public async Task UnroutingARecordingIsoIsRefusedLocallyWithTheReason()
    {
        var (vm, node, _) = Make(Recording);
        var ann = vm.Routing.Rows.Single(r => r.Name == "Ann");
        Assert.Equal(CellState.Recording, ann.IsoCells[0].State);
        await vm.Routing.ToggleAsync(ann.SubscribeCells[0]);
        Assert.Empty(node.Sent);
        Assert.Contains("Stop recording", ann.Detail);
    }

    [Fact]
    public void VideoOnFilterAndCapReadouts()
    {
        var (vm, _, _) = Make(InMeeting);
        Assert.Equal(new[] { "Ann", "Bo" }, vm.Routing.Rows.Select(r => r.Name));   // Cy has video off, self excluded
        Assert.Equal("Video on 2", vm.Routing.VideoOnLabel);
        Assert.Equal("All 3", vm.Routing.AllLabel);
        Assert.Equal("Subscribed 1/8", vm.Routing.SubscribedText);
        Assert.Equal("ISO 1/8", vm.Routing.IsoText);
        vm.Routing.VideoOnOnly = false;
        Assert.Equal(3, vm.Routing.Rows.Count);
    }

    [Fact]
    public void WaitingRoomSaysSoAndLeaveCancelsTheJoin()
    {
        var (vm, _, _) = Make("""{"type":"state","phase":"joining","maxSubscriptions":8}""");
        Assert.False(vm.Connect.LeaveVisible);                  // an ordinary join cannot be left mid-way
        Assert.StartsWith("Joining", vm.Connect.JoinButtonText);
        vm.Apply(EdgeState.Parse("""{"type":"state","phase":"joining","waitingRoom":true,"maxSubscriptions":8}"""));
        Assert.True(vm.Connect.Joining);
        Assert.Equal("In waiting room", vm.Connect.JoinButtonText);
        Assert.True(vm.Connect.LeaveVisible);
        vm.Apply(EdgeState.Parse("""{"type":"state","phase":"in-meeting","inMeeting":true,"maxSubscriptions":8}"""));
        Assert.False(vm.Connect.Joining);
    }

    [Fact]
    public void RosterCountsAreAbsentUntilTheRosterIsKnown()
    {
        var (vm, _, _) = Make("""{"type":"state","phase":"joining","maxSubscriptions":8}""");
        Assert.Equal("Video on", vm.Routing.VideoOnLabel);
        Assert.Equal("All", vm.Routing.AllLabel);
    }

    [Fact]
    public async Task RecordFormatSegmentsSendSetRecordFormat()
    {
        var (vm, node, _) = Make(InMeeting);
        await vm.Record.SetHeightCommand.ExecuteAsync(720);
        // Height only: the frame rate is per slot on Routing now.
        Assert.Equal("""{"cmd":"set-record-format","height":720}""", node.Sent[0]);
        Assert.True(vm.Record.Is720);                           // shown as pending selection
        Assert.True(vm.Record.FormatPending);
    }

    [Fact]
    public async Task FrameRateDefaultGoesWithNewRoutesAndEachSlotCanChangeIt()
    {
        var (vm, node, _) = Make(InMeeting);
        vm.Routing.DefaultFps = 60;
        var bo = vm.Routing.Rows.Single(r => r.Name == "Bo");
        await vm.Routing.ToggleAsync(bo.SubscribeCells[1]);
        Assert.Equal("""{"cmd":"subscribe","participantId":102,"on":true,"slot":2,"resolution":1080,"fps":60}""", node.Sent[0]);

        var ann = vm.Routing.Rows.Single(r => r.Name == "Ann");
        Assert.Equal(0, ann.Fps);                               // node default: as Zoom sends
        ann.Fps = 30;
        await vm.Routing.LastResolutionSend!;
        Assert.Equal("""{"cmd":"set-fps","slot":1,"fps":30}""", node.Sent[1]);
    }

    [Fact]
    public async Task ARoutedGuestsOtherCellsAreLiveAndMoveThem()
    {
        var (vm, node, _) = Make(InMeeting);
        var ann = vm.Routing.Rows.Single(r => r.Name == "Ann");
        Assert.All(ann.SubscribeCells.Skip(1), c => Assert.True(c.IsInteractive));
        await vm.Routing.ToggleAsync(ann.SubscribeCells[3]);
        // A move carries the guest's own settings: no resolution/fps sent.
        Assert.Equal("""{"cmd":"subscribe","participantId":101,"on":true,"slot":4}""", node.Sent.Single());
        Assert.Equal(CellState.Pending, ann.SubscribeCells[3].State);
    }

    [Fact]
    public async Task AnIsoCellOnAnotherColumnRoutesThere()
    {
        var (vm, node, _) = Make(InMeeting);
        var bo = vm.Routing.Rows.Single(r => r.Name == "Bo");
        Assert.True(bo.IsoCells[2].IsInteractive);
        await vm.Routing.ToggleAsync(bo.IsoCells[2]);
        Assert.Equal("""{"cmd":"subscribe","participantId":102,"on":true,"slot":3,"resolution":1080,"fps":0}""", node.Sent.Single());
    }

    [Fact]
    public async Task ClickingShowsNoPendingTextLine()
    {
        var (vm, _, _) = Make(InMeeting);
        var bo = vm.Routing.Rows.Single(r => r.Name == "Bo");
        vm.Routing.Rows.ToList();
        var task = vm.Routing.ToggleAsync(bo.SubscribeCells[1]);
        Assert.False(bo.HasDetail);                             // no line appears under the row
        await task;
    }

    [Fact]
    public async Task StartAndConfirmedStop()
    {
        var (vm, node, _) = Make(InMeeting);
        Assert.Null(vm.Record.StartBlockedReason);
        await vm.Record.PrimaryCommand.ExecuteAsync();
        Assert.Equal("""{"cmd":"record-start"}""", node.Sent.Single());

        vm.Apply(EdgeState.Parse(Recording));
        Assert.Equal("Stop recording", vm.Record.PrimaryText);
        await vm.Record.PrimaryCommand.ExecuteAsync();
        Assert.Single(node.Sent);                               // stop asks first
        Assert.True(vm.Record.ConfirmStopVisible);
        await vm.Record.ConfirmStopCommand.ExecuteAsync();
        Assert.Equal("""{"cmd":"record-stop"}""", node.Sent[1]);
    }

    [Fact]
    public void StartIsBlockedWithAReasonWhenTheEngineIsOff()
    {
        var (vm, _, _) = Make(InMeeting.Replace("\"engineOn\":true", "\"engineOn\":false"));
        Assert.Equal("Engine is off. Turn it on in Connect.", vm.Record.StartBlockedReason);
        Assert.False(vm.Record.PrimaryEnabled);
    }

    [Fact]
    public async Task FolderChoiceSendsSetRecordFolder()
    {
        var node = new RecordingNode();
        var shell = new FakeShell { Picked = @"E:\Takes" };
        var vm = new MainViewModel(node, null, shell, new FixedClock(TimeSpan.Zero));
        vm.Apply(EdgeState.Parse(InMeeting));
        string? saved = null;
        vm.Record.SaveSettings = (folder, _) => saved = folder;
        await vm.Record.ChangeFolderCommand.ExecuteAsync();
        Assert.Equal("""{"cmd":"set-record-folder","path":"E:\\Takes"}""", node.Sent.Single());
        Assert.Equal(@"E:\Takes", saved);
    }

    [Fact]
    public async Task FeedsNdiSendsImmediatelySrtWaitsForTheAddress()
    {
        var (vm, node, _) = Make(InMeeting);
        var feeds = vm.Routing.Feeds;
        Assert.True(feeds.Visible);
        await feeds.SelectNdiCommand.ExecuteAsync();
        Assert.Equal("""{"cmd":"set-feeds","mode":"ndi"}""", node.Sent.Single());

        await feeds.SelectSrtCommand.ExecuteAsync();
        Assert.Single(node.Sent);                               // SRT needs an address first
        Assert.True(feeds.IsSrt);
        feeds.Host = " 10.0.0.5 ";
        feeds.Port = "10000";
        feeds.Latency = "120";
        await feeds.ApplySrtCommand.ExecuteAsync();
        Assert.Equal("""{"cmd":"set-feeds","mode":"srt","srtHost":"10.0.0.5","srtBasePort":10000,"srtLatencyMs":120}""", node.Sent[1]);
    }

    [Fact]
    public async Task SrtCpuChoiceIsExplicitAndSurvivesStateRefresh()
    {
        const string json = """
            {"feeds":{"mode":"srt","srtHost":"pro.local","srtSoftware":false,"slots":[
              {"slot":1,"state":"sending","connected":true,"encoder":"libx264","discardedAudioFrames":48}]}}
            """;
        var (vm, node, _) = Make(json);
        var feeds = vm.Routing.Feeds;
        Assert.True(feeds.SupportsSoftware);
        Assert.False(feeds.Software);
        Assert.Contains("1 on CPU", feeds.Summary);
        Assert.Contains("48 audio frames discarded", feeds.Summary);
        Assert.Equal(Tone.Warn, feeds.SummaryTone);
        feeds.Software = true;
        vm.Apply(EdgeState.Parse(json));
        await feeds.ApplySrtCommand.ExecuteAsync();
        Assert.Contains("\"srtSoftware\":true", node.Sent.Single());
        Assert.DoesNotContain("srtPassphrase", node.Sent.Single());
    }

    [Fact]
    public void SrtSkippedVideoSlotsWarnInTheSummary()
    {
        const string json = """
            {"feeds":{"mode":"srt","srtHost":"pro.local","srtSoftware":false,"slots":[
              {"slot":1,"state":"sending","connected":true,"encoder":"nvenc","discardedAudioFrames":0,"droppedVideoSlots":90},
              {"slot":2,"state":"sending","connected":true,"encoder":"nvenc","discardedAudioFrames":0,"droppedVideoSlots":0}]}}
            """;
        var (vm, _, _) = Make(json);
        var feeds = vm.Routing.Feeds;
        Assert.Contains("90 video frames skipped", feeds.Summary);
        Assert.Equal(Tone.Warn, feeds.SummaryTone);
        vm.Apply(EdgeState.Parse(json.Replace("\"droppedVideoSlots\":90", "\"droppedVideoSlots\":0")));
        Assert.DoesNotContain("skipped", feeds.Summary);
        Assert.Equal(Tone.Live, feeds.SummaryTone);
    }

    [Fact]
    public void SrtOnCpuToKeepTheGpuForIsosIsNotAWarning()
    {
        const string json = """
            {"feeds":{"mode":"srt","srtHost":"pro.local","srtSoftware":false,"srtReservedForIsos":true,"slots":[
              {"slot":1,"state":"sending","connected":true,"encoder":"libx264","discardedAudioFrames":0,"droppedVideoSlots":0}]}}
            """;
        var (vm, _, _) = Make(json);
        var feeds = vm.Routing.Feeds;
        Assert.Contains("1 on CPU", feeds.Summary);
        Assert.Equal(Tone.Live, feeds.SummaryTone);
        // Automatic SRT that fell to the CPU on its own still warns.
        vm.Apply(EdgeState.Parse(json.Replace("\"srtReservedForIsos\":true", "\"srtReservedForIsos\":false")));
        Assert.Equal(Tone.Warn, feeds.SummaryTone);
    }

    [Fact]
    public async Task SrtPassphraseIsWriteOnly()
    {
        var (vm, node, _) = Make(InMeeting);
        var feeds = vm.Routing.Feeds;
        await feeds.SelectSrtCommand.ExecuteAsync();
        feeds.Host = "10.0.0.5";
        feeds.Passphrase = "s3cret-pass-phrase";
        await feeds.ApplySrtCommand.ExecuteAsync();
        Assert.Contains("\"srtPassphrase\":\"s3cret-pass-phrase\"", node.Sent.Single());
        Assert.Equal("", feeds.Passphrase);                     // dropped from the app once sent
    }

    [Fact]
    public async Task FeedRefusalIsShownVerbatim()
    {
        var (vm, node, _) = Make(InMeeting);
        node.Reply = _ => new EdgeCommandResult(false, "NDI runtime not found. Install NDI Tools.");
        await vm.Routing.Feeds.SelectNdiCommand.ExecuteAsync();
        Assert.Equal("NDI runtime not found. Install NDI Tools.", vm.Routing.Feeds.Error);
    }

    [Fact]
    public void TileFeedHealthComesFromTheNode()
    {
        var (vm, _, _) = Make(InMeeting.Replace("\"feeds\":{\"mode\":\"off\",\"slots\":[]}",
            "\"feeds\":{\"mode\":\"srt\",\"slots\":[{\"slot\":1,\"target\":\"x\",\"state\":\"failed\",\"framesSent\":0,\"framesSkipped\":0,\"connected\":false,\"error\":\"Pro is not listening at 10.0.0.5:10000 (turn on SRT input 1 in CoreVideo Pro). Retrying.\"}]}"));
        var tile = vm.Monitor.Tiles.Single();
        Assert.Equal("SRT \u00b7 failed", tile.FeedText);
        Assert.Equal(Tone.Error, tile.FeedTone);
        Assert.Equal("Pro is not listening at 10.0.0.5:10000 (turn on SRT input 1 in CoreVideo Pro). Retrying.", tile.FeedError);
    }

    [Fact]
    public void TileShowsNothingUnmeasured()
    {
        var (vm, _, _) = Make(InMeeting);
        var tile = vm.Monitor.Tiles.Single();
        Assert.Equal(1, tile.Slot);
        Assert.Equal("", tile.FpsText);                         // no fps measured: no "0 fps"
        Assert.Null(tile.AudioDb);                              // no audio measured: no meter
        Assert.False(tile.MeterVisible);
        Assert.False(tile.HasPicture);                          // no preview read: nothing drawn
    }

    [Fact]
    public void TakeStripTracksWorstWriterAcrossTabsAndRetiresStaleState()
    {
        var (vm, _, clock) = Make();
        const string live = """
            {"recording":{"active":true,"takeId":"abc","elapsedMs":6123,"phase":"recording","remainingSeconds":601,
             "streams":[{"slot":1,"state":"recording","msSinceVideo":3500},
                        {"slot":2,"state":"recording","writerHeartbeatMs":6000}]}}
            """;
        vm.Apply(EdgeState.Parse(live));
        Assert.True(vm.TakeVisible);
        Assert.Equal("10 usable min", vm.TakeCapacity);
        Assert.Contains("S2 writer stalled at 00:00:06", vm.WriterStatus);
        vm.SelectedScreen = Screen.Monitor;
        vm.Apply(EdgeState.Parse(live.Replace("6123","8123")));
        Assert.Contains("00:00:06", vm.WriterStatus);
        vm.Apply(EdgeState.Parse(live.Replace("6000","100")));
        Assert.Contains("S1 input stalled", vm.WriterStatus);
        vm.Apply(EdgeState.Parse("""{"recording":{"phase":"stopping","active":true}}"""));
        Assert.True(vm.TakeVisible);
        Assert.False(vm.RecVisible);
        Assert.Equal("FINALIZING", vm.TakeLabel);
        clock.Now += TimeSpan.FromSeconds(11);
        vm.Tick();
        Assert.False(vm.TakeVisible);
    }

    [Fact]
    public void HeaderShowsOnlyWhatTheNodeReported()
    {
        var (vm, _, clock) = Make();
        Assert.False(vm.HeaderValuesVisible);
        Assert.False(vm.CapVisible);
        vm.Apply(EdgeState.Parse(Recording));
        Assert.True(vm.RecVisible);
        Assert.Equal("00:00:05", vm.RecTimer);
        Assert.Equal("1/8", vm.RoutedText);
        Assert.Equal(Tone.Rec, vm.MarkTone);

        clock.Now += TimeSpan.FromSeconds(3);
        vm.Tick();
        Assert.True(vm.IsStale);
        Assert.Equal("stale 3s", vm.StaleText);
        clock.Now += TimeSpan.FromSeconds(8);
        vm.Tick();
        Assert.True(vm.IsLost);                                 // > 10 s: values removed, reason shown
        Assert.False(vm.HeaderValuesVisible);
        Assert.False(vm.ScreensVisible);
        Assert.True(vm.BannerVisible);
    }

    [Fact]
    public void NodeExitIsLoud()
    {
        var (vm, _, _) = Make(InMeeting);
        vm.NodeExited("The Edge node exited (code 3).");
        Assert.True(vm.BannerVisible);
        Assert.Equal("The Edge node exited (code 3).", vm.Banner!.Problem);
    }

    [Fact]
    public void ScreenShortcutsSelectScreens()
    {
        var (vm, _, _) = Make();
        vm.SelectScreenCommand.Execute("Monitor");
        Assert.True(vm.IsMonitor);
        vm.SelectScreenCommand.Execute(Screen.Record);
        Assert.True(vm.IsRecord);
    }
}

using System.IO.Compression;
using System.Text.Json;
using Xunit;

namespace CoreVideoEdge.Tests;

public class SupportSnapshotTests
{
    [Fact]
    public void ArchiveContainsOnlyThePreviewAndRejectsAllFreeText()
    {
        const string canary = "PRIVATE_CANARY";
        var state = EdgeState.Parse("""
            {"meetingId":"88448158822","phase":"PRIVATE_CANARY","version":"PRIVATE_CANARY","engineKind":"PRIVATE_CANARY",
             "displayName":"PRIVATE_CANARY","recordFolder":"D:\\PRIVATE_CANARY","configPath":"D:\\PRIVATE_CANARY",
             "rawMedia":{"reason":"PRIVATE_CANARY"},
             "error":"https://zoom.us/j/88448158822?pwd=PRIVATE_CANARY",
             "participants":[{"id":31059925,"name":"PRIVATE_CANARY","slot":1}],
             "subscriptions":[{"slot":1,"name":"PRIVATE_CANARY","participantId":31059925,"confirmationRequired":true}],
             "recording":{"takeId":"PRIVATE_CANARY","active":true,"phase":"PRIVATE_CANARY","remainingSeconds":480,
                "warnings":["Bearer PRIVATE_CANARY"],"markers":[{"label":"PRIVATE_CANARY"}],
                "streams":[{"slot":1,"participantId":31059925,"name":"PRIVATE_CANARY","state":"PRIVATE_CANARY",
                  "encoder":"PRIVATE_CANARY","path":"F:\\PRIVATE_CANARY","warning":"refresh_token=PRIVATE_CANARY","videoLost":3}]},
             "comms":{"mic":{"device":"PRIVATE_CANARY"},"log":["PRIVATE_CANARY"],"roster":[],"channels":[]},
             "feeds":{"mode":"PRIVATE_CANARY","srtHost":"PRIVATE_CANARY","slots":[{"slot":1,"state":"PRIVATE_CANARY",
               "target":"srt://PRIVATE_CANARY?passphrase=PRIVATE_CANARY","error":"PRIVATE_CANARY"}]}}
            """);
        var snapshot = SupportSnapshot.Capture(state);
        foreach (var forbidden in new[] {canary, "88448158822", "31059925", "zoom.us", "Bearer", "passphrase", "refresh_token"})
            Assert.DoesNotContain(forbidden, snapshot.Preview);
        Assert.Contains("safe stop", snapshot.Summary);
        using var doc = JsonDocument.Parse(snapshot.Diagnostics);
        Assert.Equal(3, doc.RootElement.GetProperty("recording").GetProperty("files")[0].GetProperty("videoLost").GetInt32());
        var temp = Directory.CreateTempSubdirectory("edge-support-");
        try
        {
            using var zip = ZipFile.OpenRead(Path.Combine(temp.FullName, snapshot.Save(temp.FullName)));
            Assert.Equal(2, zip.Entries.Count);
            using var summary = new StreamReader(zip.GetEntry("summary.txt")!.Open());
            using var data = new StreamReader(zip.GetEntry("diagnostics.json")!.Open());
            Assert.Equal(snapshot.Summary, summary.ReadToEnd());
            Assert.Equal(snapshot.Diagnostics, data.ReadToEnd());
        }
        finally { temp.Delete(true); }
    }
}

#include "TestHarness.h"
#include "edge/RecoveryCatalog.h"
#include "edge/TakeJournal.h"
#include <fstream>
#include <sstream>

namespace {
using namespace corevideo::edge;
using corevideo::rpc::Json;
namespace fs = std::filesystem;
const std::atomic<bool> running{false};

constexpr auto registered = R"({"schemaVersion":1,"takeId":"abcd","seq":1,"elapsedMs":0,"type":"registered","payload":{"slots":[{"slot":1,"file":"ISO-01-Test.mp4"}]}})" "\n";
constexpr auto started = R"({"schemaVersion":1,"takeId":"abcd","seq":2,"elapsedMs":0,"type":"started"})" "\n";

JournalPrefix readPrefix(const std::string& tail) {
  std::istringstream source(registered + tail);
  return replayJournal(source, running);
}

struct RecoveryRoot {
  fs::path root = fs::temp_directory_path() / ("edge-scan-" + std::to_string(GetCurrentProcessId()) + "-" +
                                              std::to_string(GetTickCount64()));
  fs::path index = root / "pending", takes = root / "takes", dir = takes / L"sample-\u0394";
  RecoveryRoot() {
    if (!fs::create_directory(root) || !fs::create_directory(index) || !fs::create_directories(dir))
      throw std::runtime_error("fixture collision");
  }
  ~RecoveryRoot() { std::error_code ec; fs::remove_all(root, ec); }
  Json scan() const { return scanRecovery(index, takes, running); }
  void pending() {
    std::ofstream(index / "abcd.json") << Json(Json::Object{{"schemaVersion", 1}, {"takeId", "abcd"},
        {"directory", utf8Path(dir)}}).stringify();
  }
  Json single() const {
    auto result = scan();
    const auto& list = result.get("takes")->asArray();
    if (list.size() != 1) throw std::runtime_error("expected one take");
    return list.front();
  }
};
}  // namespace

TEST(RecoveryCatalog, StopsAtFirstInvalidEvent) {
  const auto torn = readPrefix(std::string(started) + "{\"type\":");
  EXPECT_EQ(torn.warning, "torn-tail");
  EXPECT_EQ(torn.events, 2);
  const auto broken = readPrefix("not-json\n" + std::string(started));
  EXPECT_EQ(broken.events, 1);
  EXPECT_EQ(broken.warning, "invalid-event");
  EXPECT_EQ(readPrefix("{\"schemaVersion\":2}\n").warning, "unsupported-version");
  EXPECT_EQ(readPrefix("{\"schemaVersion\":1,\"seq\":3}\n").warning, "sequence-gap");
  EXPECT_EQ(readPrefix(std::string(66000, 'X')).warning, "oversized-event");
  EXPECT_FALSE(Json::parse(std::string(256, '[') + std::string(256, ']')));
  EXPECT_FALSE(Json::parse("{\"seq\":1,\"seq\":2}"));
}

TEST(RecoveryCatalog, OfflineDriveAndInterruptedRenameRemainDiscoverable) {
  RecoveryRoot f;
  f.pending();
  fs::remove(f.dir);
  EXPECT_EQ(f.single().getString("status"), "unavailable");
  fs::create_directory(f.dir);
  std::ofstream(f.dir / "take.events.jsonl") << registered << started;
  std::ofstream(f.dir / "manifest.json.tmp") << "{\"complete\":true}";
  std::ofstream(f.dir / ".take.lock");
  const auto row = f.single();
  EXPECT_EQ(row.getString("status"), "incomplete");
  EXPECT_TRUE(row.get("temporaryManifest")->asBool());
  EXPECT_EQ(row.stringify(), f.single().stringify());
  EXPECT_TRUE(fs::exists(f.index / "abcd.json"));
}

TEST(RecoveryCatalog, SkipsLiveOwnerAndDeduplicatesStaleIndex) {
  RecoveryRoot f;
  TakeJournal journal;
  Json::Array slots{Json::Object{{"file","ISO-01-Test.mp4"},{"slot",1}}};
  ASSERT_TRUE(journal.open(f.index, f.dir, "abcd", {{"slots", slots}}));
  EXPECT_TRUE(f.scan().get("takes")->asArray().empty());
  EXPECT_EQ(f.scan().getNumber("skippedLocked"), 1);
  journal.post("started", 0, {});
  std::ofstream(f.dir / "manifest.json") << R"({"product":"CoreVideo Edge","takeId":"abcd","complete":true})";
  ASSERT_TRUE(journal.finish(true, 100, {}));
  f.pending();
  EXPECT_EQ(f.single().getString("status"), "closed");
  EXPECT_EQ(f.single().getString("takeId"), "abcd");
}

TEST(RecoveryCatalog, SkipsWriterAfterNodeLeaseDisappears) {
  RecoveryRoot f;
  f.pending();
  std::ofstream(f.dir / "take.events.jsonl") << registered;
  std::ofstream(f.dir / ".take.lock");
  const auto path = f.dir / "ISO-01-Test.mp4";
  HANDLE writer = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, 0, nullptr);
  EXPECT_TRUE(writer != INVALID_HANDLE_VALUE);
  const auto busy = f.scan();
  CloseHandle(writer);
  EXPECT_EQ(busy.getNumber("skippedLocked"), 1);
  EXPECT_TRUE(busy.get("takes")->asArray().empty());
  EXPECT_EQ(f.single().getString("status"), "incomplete");
}

TEST(RecoveryCatalog, LegacyOrphanAndUntrustedPaths) {
  RecoveryRoot f;
  std::ofstream(f.dir / "ISO-01-Test.mp4");
  EXPECT_EQ(f.single().getString("status"), "orphan");
  std::ofstream(f.dir / "manifest.json") << R"({"product":"CoreVideo Edge","complete":true})";
  EXPECT_EQ(f.single().getString("status"), "legacy");
  EXPECT_FALSE(safeMediaName("ISO-../other.mp4"));
  EXPECT_FALSE(safeMediaName("ISO-01-x:stream.mp4"));
  EXPECT_FALSE(safeMediaName("ISO-01-..\\test.mp4"));
  EXPECT_FALSE(localTakePath(f.dir / ".." / "sample"));
  EXPECT_FALSE(localTakePath(L"\\\\host\\share\\take"));
  EXPECT_FALSE(localTakePath(L"\\\\?\\C:\\take"));
  const std::atomic<bool> cancel{true};
  auto stopped = scanRecovery(f.index, f.takes, cancel);
  EXPECT_TRUE(stopped.get("cancelled")->asBool());
  EXPECT_TRUE(stopped.get("takes")->asArray().empty());
}

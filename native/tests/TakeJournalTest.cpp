#include "TestHarness.h"
#include "edge/TakeJournal.h"
#include "edge/VerifiedCopy.h"
#include <fstream>

namespace {
namespace fs = std::filesystem;
using corevideo::edge::TakeJournal;
using corevideo::rpc::Json;

struct Fixture {
  fs::path root = fs::temp_directory_path() / ("edge-journal-" + std::to_string(GetCurrentProcessId()) + "-" +
                                               std::to_string(GetTickCount64()));
  fs::path dir = root / L"take-\u0394";
  fs::path index = root / "pending";
  fs::path events = dir / "take.events.jsonl";
  Fixture() {
    if (!fs::create_directory(root) || !fs::create_directory(dir)) throw std::runtime_error("fixture collision");
  }
  ~Fixture() { std::error_code ec; fs::remove_all(root, ec); }
  bool owned() const {
    auto file = CreateFileW((dir / ".take.lock").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
    CloseHandle(file);
    return false;
  }
};
}  // namespace

TEST(VerifiedCopy, RereadsTheDestinationAndRefusesCorruptOrLinkedRetries) {
  Fixture f;
  const auto source = f.dir / "source", target = f.root / "copy";
  std::ofstream(source, std::ios::binary) << "abc";
  std::atomic<bool> cancel = true;
  using namespace corevideo::edge;
  EXPECT_EQ(verifiedCopy(source, target, cancel).status, std::string("cancelled"));
  EXPECT_FALSE(fs::exists(target));
  cancel = false;
  auto result = verifiedCopy(source, target, cancel);
  ASSERT_TRUE(result.status == "verified");
  EXPECT_EQ(result.sha256, std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  EXPECT_EQ(verifiedCopy(source, target, cancel).status, std::string("verified"));
  std::ofstream(target, std::ios::binary) << "xyz";
  EXPECT_EQ(verifiedCopy(source, target, cancel).status, std::string("hash-mismatch"));
  EXPECT_EQ(std::ifstream(target).get(), int('x'));
  EXPECT_EQ(std::ifstream(source).get(), int('a'));
  auto linked = f.root / "linked";
  fs::create_hard_link(source, linked);
  EXPECT_EQ(verifiedCopy(source, linked, cancel).status, std::string("destination-unavailable"));
  EXPECT_TRUE(publishReport(f.root / "report", "original", cancel));
  EXPECT_TRUE(publishReport(f.root / "report", "original", cancel));
  EXPECT_FALSE(publishReport(f.root / "report", "changed", cancel));
  EXPECT_FALSE(compareDisks(f.root, f.dir) == "distinct");
}

TEST(TakeJournal, RegistersAndLocksBeforeCaptureThenFlushesInOrder) {
  Fixture f;
  TakeJournal journal;
  ASSERT_TRUE(journal.open(f.index, f.dir, "abcd", {{"slots", Json::Array{1}}}));
  EXPECT_TRUE(f.owned());
  EXPECT_TRUE(fs::file_size(f.events) > 0);
  EXPECT_TRUE(fs::exists(f.index / "abcd.json"));
  TakeJournal second;
  EXPECT_FALSE(second.open(f.index, f.dir, "2222", {}));
  EXPECT_FALSE(fs::exists(f.index / "2222.json"));
  journal.post("started", 0, {});
  journal.post("gap-start", 1000, {{"reason", "video-unavailable"}}, 1);
  ASSERT_TRUE(journal.finish(true, 2100, {{"reason", "operator"}}));
  EXPECT_FALSE(f.owned());
  EXPECT_FALSE(fs::exists(f.index / "abcd.json"));
  std::ifstream in(f.events);
  std::string line;
  for (int i = 1; i <= 4; ++i) {
    ASSERT_TRUE(std::getline(in, line));
    const auto row = Json::parse(line);
    ASSERT_TRUE(row);
    EXPECT_EQ(row->getNumber("seq"), i);
    EXPECT_EQ(row->getString("takeId"), "abcd");
    if (i == 3) EXPECT_EQ(row->getNumber("slot"), 1);
    if (i == 4) {
      const auto* payload = row->get("payload");
      ASSERT_TRUE(payload);
      const auto commit = payload->getNumber("priorWorstCommitMs", -1);
      const auto wait = payload->getNumber("priorWorstQueueMs", -1);
      const auto write = payload->getNumber("priorWorstFlushMs", -1);
      const auto seq = payload->getNumber("priorSlowestCommitSeq", -1);
      EXPECT_TRUE(wait >= 0 && write >= 0 && commit >= wait && commit >= write);
      EXPECT_TRUE(seq >= 2 && seq < 4);
    }
    if (i == 4) EXPECT_EQ(row->getString("type"), "closed");
  }
  EXPECT_FALSE(std::getline(in, line));
}

TEST(TakeJournal, RetainsInterruptedRegistrationAndRefusesIndexCollisions) {
  Fixture f;
  {
    TakeJournal journal;
    ASSERT_TRUE(journal.open(f.index, f.dir, "aaaa", {}));
    journal.post("started", 0, {});
  }
  EXPECT_FALSE(f.owned());
  EXPECT_TRUE(fs::exists(f.index / "aaaa.json"));
  const auto other = f.root / "other";
  fs::create_directory(other);
  TakeJournal reused;
  EXPECT_FALSE(reused.open(f.index, other, "aaaa", {}));
  EXPECT_FALSE(fs::exists(other / "take.events.jsonl"));
  EXPECT_FALSE(reused.open(f.index, other, "../wrong", {}));
}

TEST(TakeJournal, JournalFailureKeepsPendingEntryDespiteCompletedFiles) {
  Fixture f;
  TakeJournal journal;
  ASSERT_TRUE(journal.open(f.index, f.dir, "1111", {}));
  journal.post("checkpoint", 1000, {{"overflow", std::string(66000, 'x')}});
  EXPECT_FALSE(journal.finish(true, 2500, {}));
  EXPECT_TRUE(journal.failed());
  EXPECT_TRUE(fs::exists(f.index / "1111.json"));
  EXPECT_FALSE(f.owned());
}

TEST(TakeJournal, DrainsWhileLockedAndInvalidatesManifestOnTerminalWriteFailure) {
  Fixture f;
  TakeJournal journal;
  ASSERT_TRUE(journal.open(f.index, f.dir, "aaaa", {}));
  ASSERT_TRUE(journal.post("started", 0, {}));
  journal.drain();
  EXPECT_TRUE(f.owned());
  EXPECT_FALSE(journal.post("checkpoint", 1000, {}));
  bool invalidated = false;
  EXPECT_FALSE(journal.finish(true, 2000, {{"oversized", std::string(66000, 'x')}}, [&] {
    invalidated = f.owned() && journal.writeFailed();
  }));
  EXPECT_TRUE(invalidated);
  EXPECT_FALSE(f.owned());
  EXPECT_TRUE(fs::exists(f.index / "aaaa.json"));
  EXPECT_FALSE(journal.finish(true, 2000, {}));
}

TEST(TakeJournal, ManifestCollisionPreservesBothExistingPaths) {
  Fixture f;
  const auto manifest = f.dir / "manifest.json";
  ASSERT_TRUE(corevideo::edge::saveManifest(manifest, "original"));
  std::ofstream(f.dir / "manifest.json.tmp") << "existing";
  EXPECT_FALSE(corevideo::edge::saveManifest(manifest, "replacement"));
  std::string a, b;
  std::ifstream(manifest) >> a;
  std::ifstream(f.dir / "manifest.json.tmp") >> b;
  EXPECT_EQ(a, std::string("original"));
  EXPECT_EQ(b, std::string("existing"));
}

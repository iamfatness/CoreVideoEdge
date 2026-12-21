#pragma once

// One ISO take: a session folder, one IsoSourceRecorder per selected source,
// one shared epoch, and manifest.json.
//
//   <RecordingFolder>/<prefix>-<yyyymmdd-hhmmss>/
//     ISO-01-<SafeName>.mp4
//     ISO-02-<SafeName>.mp4
//     manifest.json
//
// (CoreVideo Pro's layout, docs/iso-record-spec.md section 5, minus
// Program.mp4: an Edge node has no program.)
//
// Loud failures, never a silent fallback: an empty, uncreatable or unwritable
// folder, or a volume without room for a short take, refuses to start. There is
// no %TEMP% path anywhere in Edge.

#include "edge/IsoSourceRecorder.h"
#include "edge/TakeJournal.h"
#include "edge/RecordingCapacity.h"
#include <optional>
#include <future>
#ifdef EDGE_ISO_PROCESS
#include "IsoProcess.h"
#endif

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace corevideo::edge {

struct IsoSourceRequest {
  int slot = 0;
  std::string slotUuid;
  std::uint32_t participantId = 0;
  std::string displayName;
  std::uint32_t generation = 0;
  int constantFps = 0;  // this slot's rate (Routing): 0 = as Zoom sends, 30 | 60
};

struct IsoSessionRequest {
  std::string takeId;
  std::filesystem::path folder;
  std::string prefix = "edge";
  std::string meetingId;
  std::string nodeName;
  std::string shmPrefix;
  std::uint32_t isoRingEpoch = 0;
  IsoWriterSettings writer;
  RecordingPlan plan;
  std::vector<IsoSourceRequest> sources;  // in ISO-NN order
};

bool allIsosFinalized(const std::vector<IsoSourceHealth>& streams);
std::string isoMediaWarning(const IsoSourceHealth& stream);

// Pure: "<prefix>-<stamp>" with the prefix made filename-safe.
std::string sessionFolderName(const std::string& prefix, const std::string& stamp);
// Pure: "ISO-01-<SafeName>.mp4".
std::string isoFileName(int index, const std::string& displayName, const std::string& sourceId);

class IsoSession {
 public:
  IsoSession() = default;
  ~IsoSession();

  // Returns an empty string on success, else the refusal the operator sees.
  std::string prepare(const IsoSessionRequest& request, const std::atomic<bool>& cancelled);
  // Called only after the controller revalidates the frozen routes.
  void begin(std::int64_t epoch100ns);
  void cancelPrepared();
  [[nodiscard]] bool released() const;
  void discardFinishedWriters();
  void setProgress(std::vector<IsoSourceHealth> snapshot);
  [[nodiscard]] std::vector<IsoSourceHealth> progress() const;
  // Finalizes every file (in parallel) and rewrites manifest.json.
  void stop(std::int64_t stopAt = 0, std::string reason = "shutdown");

  [[nodiscard]] bool active() const { return active_; }
  [[nodiscard]] const std::filesystem::path& sessionDir() const { return sessionDir_; }
  [[nodiscard]] std::int64_t epoch100ns() const { return epoch100ns_; }
  [[nodiscard]] const std::string& startedUtc() const { return startedUtc_; }
  [[nodiscard]] std::vector<IsoSourceHealth> health() const;
  void pollStorage(bool probe);
  const std::optional<DiskEstimate>& capacity() const { return capacity_; }
  const std::string& volumeWarning() const { return volumeWarning_; }
  [[nodiscard]] std::string diskWarning() const {
    if (!manifestError_.empty()) return manifestError_;
    if (journal_.writeFailed()) return "Recovery journal failed. Keep the take folder for inspection.";
    if (journal_.failed()) return "Recovery journal update took " + std::to_string(journal_.worstCommitMs()) +
        " ms. Keep the take folder for inspection.";
    if (journal_.delayed()) return "Recovery journal delayed. Check the recording drive.";
    return volumeWarning_;
  }
  bool mark(const std::string& label, std::int64_t elapsedMs);
  void hold(int slot, const std::string& reason);
  void rebind(int slot, std::uint32_t participantId, std::uint32_t generation);

 private:
  void writeManifest(bool final);
  void updateProgress(const IsoSourceHealth& stream);
  mutable std::mutex progressMutex_;
  std::vector<IsoSourceHealth> progress_;

  TakeJournal journal_;
  unsigned markers_ = 0;
  std::int64_t checkpointAt_ = 0;
  std::int64_t elapsedAtStop_ = 0;
  std::string stopReason_;
  std::vector<std::string> gaps_, held_;
  void checkpoint(std::int64_t now);
  IsoSessionRequest request_;
  std::filesystem::path sessionDir_;
  std::int64_t epoch100ns_ = 0;
  std::string startedUtc_;
  std::string stoppedUtc_;
  std::string manifestError_, volumeWarning_;
  bool manifestDirty_ = false;
  std::future<std::string> manifestWrite_;
  struct StorageReading {
    std::int64_t epoch = 0, measuredAt = 0;
    std::string warning;
    std::optional<std::uint64_t> available;
    std::vector<std::int64_t> bytes;
  };
  struct Growth {
    std::int64_t bytes = -1, changedAt = 0;
    bool failed = false;
  };
  std::optional<DiskEstimate> capacity_;
  struct Sample { std::int64_t at; std::uint64_t total; };
  std::deque<Sample> samples_;
  std::vector<Growth> growth_;
  std::vector<std::filesystem::path> files_;
  std::future<StorageReading> volumeProbe_;
  std::int64_t probeStarted_ = 0;
#ifdef EDGE_ISO_PROCESS
  using Recorder = IsoProcess;
#else
  using Recorder = IsoSourceRecorder;
#endif
  std::vector<std::unique_ptr<Recorder>> recorders_;
  std::vector<std::vector<std::uint32_t>> participantHistory_;
  bool active_ = false;
};

std::string utcNowIso8601();

}  // namespace corevideo::edge

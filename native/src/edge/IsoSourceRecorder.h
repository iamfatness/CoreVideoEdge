#pragma once

// Records ONE subscribed participant to ONE ISO MP4: that participant's video
// (from the engine's per-source ISO arrival ring, every frame, not the
// latest-wins preview region) and that participant's isolated, pre-mix audio
// (from the per-source audio ring), both on the take's shared epoch.
//
// Owns two threads. All Media Foundation work happens on one; the other
// reads the rings and queues the media for it (IsoWriteQueue.h, Pro #1702).

#include "edge/IsoMp4Writer.h"
#include "edge/IsoWriteQueue.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

namespace corevideo::edge {

inline std::uint64_t bindingKey(std::uint32_t participant, std::uint32_t generation) {
  return (std::uint64_t{generation} << 32) | participant;
}
inline std::string mediaUuid(const std::string& slot, std::uint32_t generation) {
  return generation ? slot + "-g" + std::to_string(generation) : slot;
}

struct IsoSourceConfig {
  int index = 0;                 // NN in ISO-NN-<name>.mp4
  int slot = 0;
  std::string slotUuid;          // engine source_uuid ("edge-s1")
  std::uint32_t participantId = 0;
  std::uint32_t generation = 0;
  const std::atomic<std::uint64_t>* sharedBinding = nullptr;
  std::string displayName;
  std::filesystem::path path;
  std::string shmPrefix;         // ipc_shm_prefix(engine instance token)
  std::uint32_t isoRingEpoch = 0;  // value sent with the engine's iso_video command
  IsoWriterSettings writer;
  std::atomic<std::int64_t>* progress = nullptr;
};

struct IsoSourceHealth {
  std::int64_t worstDrain100ns = 0, worstGap100ns = 0;
  std::int64_t worstRead100ns = 0, worstConform100ns = 0, worstVideoWrite100ns = 0;
  std::int64_t worstAudioWrite100ns = 0, finalize100ns = 0;
  std::int64_t heartbeatAgeMs = -1, msSinceGrowth = -1;
  bool probeFailed = false;
  std::int64_t observedBytes = -1;
  int index = 0;
  int slot = 0;
  std::string displayName;
  std::uint32_t participantId = 0;
  std::string path;
  std::string state;            // opening | recording | finalizing | finalized | failed
  std::string encoder;          // measured: hardware | software | ""
  std::int64_t videoFrames = 0;       // real frames written
  std::int64_t prerollFrames = 0;
  std::int64_t heldRepeats = 0;       // held frame re-queued while the camera stalled (not frames)
  std::int64_t videoDropped = 0;      // refused: encoder backlog or the 1 s write queue was full (a defect if > 0)
  std::int64_t encoderBacklogPeak = 0;  // most samples the Sink Writer ever held unwritten
  std::int64_t writeQueueDepth = 0;   // pictures the write queue can hold (one second at the capture rate)
  std::int64_t writeQueuePeak = 0;    // most pictures ever waiting for the writer
  std::int64_t cadenceRepeats = 0;    // constant-rate mode: grid slots filled by repeating a frame
  std::int64_t cadenceSkipped = 0;    // constant-rate mode: arrivals replaced within one grid slot
  std::int64_t videoLost = 0;        // arrivals the ring overwrote/tore before we read them
  std::int64_t audioSamples = 0;      // real (non-silence) samples written, per channel
  std::int64_t silenceSamples = 0;    // silence-fill written, per channel
  std::int64_t audioLostPackets = 0;
  std::uint32_t lastWidth = 0;        // last frame actually received from Zoom
  std::uint32_t lastHeight = 0;
  std::int64_t msSinceVideo = -1;     // -1: none received yet this take
  std::int64_t msSinceAudio = -1;
  std::int64_t bytes = 0;
  std::string warning;                // sticky: first writer/format failure
};

class IsoSourceRecorder {
 public:
  IsoSourceRecorder() = default;
  ~IsoSourceRecorder();
  IsoSourceRecorder(const IsoSourceRecorder&) = delete;
  IsoSourceRecorder& operator=(const IsoSourceRecorder&) = delete;

  // Opens the file on the recorder thread and waits for the result, so a bad
  // path or a refused encoder is reported here, before the take is announced.
  // Nothing is read until begin().
  bool start(const IsoSourceConfig& config, std::string& error);
  // Sets the shared epoch and starts reading. Called once every file of the
  // take has opened, so no file's head waits on another file's encoder setup.
  void begin(std::int64_t epoch100ns);
  // Bring the files to `stop100ns` (steady clock), finalize, and join.
  void stop(std::int64_t stop100ns);
  void setParticipant(std::uint32_t participantId, std::uint32_t generation);
  [[nodiscard]] IsoSourceHealth health() const;

 private:
  void run();
  // Shared between the two threads. The reader publishes the dropped total,
  // so it stays current while the writer is blocked.
  struct WriterShare {
    std::atomic<bool> failed{false};
    std::atomic<std::int64_t> queueDropped{0};   // refused by the full write queue
    std::atomic<std::int64_t> writerDropped{0};  // refused by the encoder backlog
    std::atomic<std::int64_t> encoderBacklog{0};
  };
  void readRings(std::int64_t epoch, IsoWriteQueue& queue, WriterShare& share, std::int64_t& realAudio);
  void setWarning(const std::string& text);

  IsoSourceConfig config_;
  std::thread thread_;
  std::atomic<bool> stopRequested_{false};
  std::atomic<bool> begun_{false};
  std::atomic<std::int64_t> epoch100ns_{0};
  std::atomic<std::int64_t> stopAt100ns_{0};

  std::mutex openMutex_;
  bool openDone_ = false;
  bool openOk_ = false;
  std::string openError_;
  std::condition_variable_any openCv_;

  mutable std::mutex healthMutex_;
  IsoSourceHealth health_;
  std::atomic<std::uint64_t> binding_{0};
};

}  // namespace corevideo::edge

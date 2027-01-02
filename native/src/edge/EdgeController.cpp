#include "edge/EdgeController.h"
#include "edge/RecoveryCatalog.h"

#include "core/BoundedAsyncLog.h"
#include "edge/MeetingInput.h"
#include "edge/SteadyClock.h"
#include "edge/JoinFailureText.h"
#include "edge/CommsRelay.h"
#include "edge/SrtFeedArgs.h"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <filesystem>

namespace corevideo::edge {
namespace {

using rpc::Json;
using Clock = std::chrono::steady_clock;

constexpr auto kAuthTimeout = std::chrono::seconds(60);
constexpr auto kJoinTimeout = std::chrono::seconds(90);
constexpr auto kEngineSilence = std::chrono::seconds(10);
constexpr auto kReceivingWindow = std::chrono::seconds(3);
constexpr auto kRoomMoveTimeout = std::chrono::seconds(90);
// Zoom SDK MeetingStatus values (meeting_service_interface.h; unchanged in SDK 7.1.5).
constexpr int kStatusReconnecting = 5;
constexpr int kStatusJoinBreakout = 14;
constexpr int kStatusLeaveBreakout = 15;

// CoreVideo Pro's embedded Meeting SDK public app key
// (native/src/config/ZoomMeetingSdkConfig.h). A PUBLIC client identifier, not a
// secret. Used only when no SDK JWT is supplied, exactly as Pro does.
constexpr const char* kEmbeddedZoomPublicAppKey = "y6sIWSwiTZe1JygMx4C9EQ";

std::string env(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

std::string firstNonEmpty(const std::string& a, const std::string& b) { return a.empty() ? b : a; }

std::int64_t msSince(Clock::time_point then) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - then).count();
}

}  // namespace

const char* EdgeController::phaseName(Phase phase) {
  switch (phase) {
    case Phase::Idle: return "idle";
    case Phase::Starting: return "starting-engine";
    case Phase::Authenticating: return "authenticating";
    case Phase::Joining: return "joining";
    case Phase::InMeeting: return "in-meeting";
    case Phase::Leaving: return "leaving";
    case Phase::Failed: return "failed";
  }
  return "unknown";
}

EdgeController::EdgeController(EdgeOptions options, Output output)
    : options_(std::move(options)), output_(std::move(output)) {
  book_.setCap(options_.config.maxSubscriptions);
  book_.setConfigNames(options_.config.subscribe);
  recordFolder_ = options_.config.recordFolder;
  filePrefix_ = options_.config.filePrefix.empty() ? "edge" : options_.config.filePrefix;
  displayName_ = options_.config.displayName.empty() ? defaultDisplayName() : options_.config.displayName;
}

EdgeController::~EdgeController() {
  endTransmission();
  if (operation_.valid()) operation_.wait();
  if (session_.active()) session_.stop();
  preview_.stop();
  feeds_.stopAll();
  engine_.stop();
}

void EdgeController::post(Item item) {
  {
    std::lock_guard<std::mutex> lock(queueMutex_);
    queue_.push_back(std::move(item));
  }
  queueCv_.notify_one();
}

void EdgeController::postCommand(std::string line) { post(Command{std::move(line)}); }
void EdgeController::postEndOfInput() { post(EndOfInput{}); }

int EdgeController::run() {
  {
    std::string previewError;
    if (!preview_.start(PreviewPublisher::defaultDir(), previewError))
      warnings_.push_back("Monitor previews unavailable: " + previewError);
  }
  publishState(true);
  while (!quit_) {
    std::deque<Item> batch;
    {
      std::unique_lock<std::mutex> lock(queueMutex_);
      queueCv_.wait_for(lock, std::chrono::milliseconds(operation_.valid() ? 15 : 100), [this] { return !queue_.empty(); });
      batch.swap(queue_);
    }
    for (auto& item : batch) {
      if (auto* command = std::get_if<Command>(&item)) handleCommand(command->line);
      else if (auto* notice = std::get_if<EngineNotice>(&item)) handleNotice(*notice);
      else { endTransmission(); shutdownCause_ = StopCause::ParentGone; quit_ = true; }  // parent EOF
      if (quit_) break;
    }
    if (quit_) break;
    tick();
    publishState();
  }
  pollConfirmation();
  pollPreflight();
  if (mediaJob_) mediaJob_->cancel = true;
  if (cancelScan_) {
    *cancelScan_ = true;
    pollScan();
  }
  if (take_.busy()) stopTake(shutdownCause_ == StopCause::ParentGone ? "Control lost. Recording stopped." : "", shutdownCause_);
  while (operation_.valid()) {
    operation_.wait_for(std::chrono::milliseconds(50));
    pollTake();
    markDirty();
    publishState();
  }
  engine_.stop();
  publishState(true);
  return 0;
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

void EdgeController::reply(const std::string& id, const std::string& error) {
  Json::Object object{{"type", "result"}, {"ok", error.empty()}};
  if (!id.empty()) object.emplace("id", id);
  if (!error.empty()) object.emplace("error", error);
  output_(Json(std::move(object)).stringify(), false);
}

void EdgeController::handleCommand(const std::string& line) {
  std::string parseError;
  const auto parsed = Json::parse(line, &parseError);
  if (!parsed || !parsed->isObject()) {
    reply({}, "Command is not a JSON object.");
    return;
  }
  const auto& c = *parsed;
  const auto cmd = c.getString("cmd");
  const auto id = c.getString("id");
  // Never log the line itself: join commands carry tokens.
  core::nativeLogf("[control] %s\n", cmd.c_str());
  std::string error;
  if (cmd == "state") {
    publishState(true);
  } else if (cmd == "join") {
    error = cmdJoin(c);
  } else if (cmd == "leave") {
    error = cmdLeave();
  } else if (cmd == "confirm-rebind") {
    error = cmdConfirm(c);
    if (error.empty()) return;
  } else if (cmd == "subscribe") {
    error = cmdSubscribe(c);
  } else if (cmd == "set-fps") {
    error = cmdSetFps(c);
  } else if (cmd == "set-resolution") {
    error = cmdSetResolution(c);
  } else if (cmd == "unsubscribe-slot") {
    error = cmdUnsubscribeSlot(c);
  } else if (cmd == "iso") {
    error = cmdIso(c);
  } else if (cmd == "set-record-folder") {
    if (take_.busy()) error = "Stop recording before changing the record folder.";
    else recordFolder_ = trimCopy(c.getString("path"));
  } else if (cmd == "set-file-prefix") {
    if (take_.busy()) error = "Stop recording before changing the file prefix.";
    else filePrefix_ = trimCopy(c.getString("prefix")).empty() ? "edge" : trimCopy(c.getString("prefix"));
  } else if (cmd == "engine") {
    error = cmdEngine(c);
  } else if (cmd == "set-feeds") {
    error = cmdSetFeeds(c);
  } else if (cmd == "set-record-format") {
    error = cmdRecordFormat(c);
  } else if (cmd == "verify-take" || cmd == "recover-copy" || cmd == "backup-take") {
    error = startMediaJob(c);
    if (error.empty()) {
      output_(Json(Json::Object{{"type","result"}, {"ok",true}, {"id",id},
                                {"jobId",mediaJob_->id}}).stringify(), false);
      publishState(true);
      return;
    }
  } else if (cmd == "cancel-job") {
    if (!mediaJob_ || mediaJob_->id != c.getString("jobId") || mediaJob_->done)
      error = "Job no longer active.";
    else mediaJob_->cancel = true;
  } else if (cmd == "list-recovery") {
    error = startScan(id, c.getString("root", recordFolder_));
    if (error.empty()) return;
  } else if (cmd == "mark-take") {
    const auto label = trimCopy(c.getString("label"));
    if (take_.phase() != TakePhase::Recording || c.getString("takeId") != take_.key().id)
      error = "Choose the active take.";
    else if (label.empty() || label.size() > 80 ||
             label.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 _-.") != std::string::npos)
      error = "Use 1 to 80 letters A-Z, numbers, spaces, dots, underscores or dashes.";
    else {
      const auto elapsed = (steadyNow100ns() - take_.epoch()) / 10'000;
      if (!session_.mark(label, elapsed)) error = "Marker could not be queued. Check the journal or marker limit.";
      else {
        output_(Json(Json::Object{{"type","result"}, {"ok",true}, {"id",id},
                  {"elapsedMs",static_cast<double>(elapsed)}}).stringify(), false);
        return;
      }
    }
  } else if (cmd == "record-preflight") {
    error = cmdPreflight(c);
    if (error.empty()) return;
  } else if (cmd == "record-start") {
    if (take_.phase() == TakePhase::Opening) {
      if (startIds_.size() >= 64) error = "Start already pending. Wait for completion.";
    } else {
      error = cmdRecordStart(c);
    }
    if (error.empty()) {
      startIds_.push_back(id);
      publishState(true);
      return;  // reply after all writers open or cleanup completes
    }
  } else if (cmd == "record-stop") {
    const auto* expected = c.get("expectedTakeId");
    if (expected && (!expected->isString() || expected->asString() != take_.key().id))
      error = "The requested take is no longer current. Check Record.";
    else if (!take_.busy()) error = "Not recording.";
    else if (take_.phase() == TakePhase::Incomplete) error = "Waiting for the previous writers to exit.";
    else if (stopIds_.size() >= 64) error = "Stop is already pending. Wait for completion.";
    else {
      stopIds_.push_back(id);
      if (take_.phase() == TakePhase::Stopping) publishState(true);
      else stopTake({}, StopCause::Operator);
      return;
    }
  } else if (isCommsVerb(cmd)) {
    error = cmdComms(cmd, c);
  } else if (cmd == "quit") {
    endTransmission();
    quit_ = true;
  } else {
    error = "Unknown command: " + cmd;
  }
  reply(id, error);
  markDirty();
}

std::string EdgeController::cmdJoin(const Json& c) {
  if (phase_ != Phase::Idle && phase_ != Phase::Failed) return "Already in or joining a meeting. Leave first.";
  const auto input = parseMeetingInput(c.getString("meeting"), c.getString("passcode"));
  if (!input.ok()) return input.error;
  const auto enginePath = options_.enginePath;
  if (!std::filesystem::exists(pathFromUtf8(enginePath))) {
    return "Zoom engine not found at " + enginePath +
           ". Build it with ZOOM_SDK_DIR set, or start Edge with --fake for the synthetic meeting.";
  }

  PendingJoin join;
  join.meetingId = input.meetingId;
  join.passcode = input.passcode;
  join.displayName = firstNonEmpty(trimCopy(c.getString("displayName")), displayName_);
  join.onBehalfToken = firstNonEmpty(c.getString("onBehalfToken"), env("COREVIDEO_ZOOM_ON_BEHALF_TOKEN"));
  join.userZak = firstNonEmpty(c.getString("userZak"), env("COREVIDEO_ZOOM_USER_ZAK"));
  join.appPrivilegeToken = firstNonEmpty(c.getString("appPrivilegeToken"), env("COREVIDEO_ZOOM_APP_PRIVILEGE_TOKEN"));
  const auto* end = c.get("endOtherMeeting");
  join.endOtherMeeting = end && end->asBool(false);

  // SDK auth: a broker-issued JWT (from Sign in with Zoom) replaces the public
  // app key, exactly as in Pro's applyJoinCredentialsFromPayload.
  modules::ZoomEngineInitCommand init;
  init.jwt = firstNonEmpty(c.getString("sdkJwt"), env("COREVIDEO_ZOOM_SDK_JWT"));
  if (init.jwt.empty()) init.publicAppKey = firstNonEmpty(env("COREVIDEO_ZOOM_PUBLIC_APP_KEY"), kEmbeddedZoomPublicAppKey);

  lastError_.clear();
  warnings_.clear();
  canEndOtherSession_ = false;
  movingRooms_ = awaitingArrival_ = false;
  ++rosterRevision_;
  generations_.clear();
  holdStart_.clear();
  roster_.clear();
  rosterKnown_ = false;
  rawMediaActive_.reset();
  rawMediaReason_.clear();
  received_.clear();
  book_.clear();
  zoomGrant_.clear();
  meetingId_ = join.meetingId;

  phase_ = Phase::Starting;
  phaseSince_ = Clock::now();
  publishState(true);
  std::string error;
  if (!engine_.start(enginePath, [this](EngineNotice notice) { post(std::move(notice)); }, error)) {
    fail(error);
    return error;
  }
  lastEngineLine_ = Clock::now();
  pendingJoin_ = std::move(join);
  phase_ = Phase::Authenticating;
  phaseSince_ = Clock::now();
  if (!engine_.send(modules::buildZoomEngineInitCommand(init))) {
    fail("Could not send the SDK init command to the Zoom engine.");
    return lastError_;
  }
  return {};
}

std::string EdgeController::cmdLeave() {
  endTransmission();
  waitingRoom_ = false;
  movingRooms_ = awaitingArrival_ = false;
  if (phase_ == Phase::Idle) return {};
  if (take_.busy()) stopTake("Stopped because the node left the meeting.", StopCause::Leave);
  pendingJoin_.reset();
  if (phase_ == Phase::InMeeting || phase_ == Phase::Joining) {
    phase_ = Phase::Leaving;
    phaseSince_ = Clock::now();
    (void)engine_.send(modules::buildZoomEngineLeaveCommand());
    return {};
  }
  stopEngine();
  phase_ = Phase::Idle;
  return {};
}

std::vector<RosterEntry> EdgeController::rosterEntries() const {
  std::vector<RosterEntry> entries;
  for (const auto& p : roster_) entries.push_back({p.id, p.displayName, p.isMe, p.persistentId});
  return entries;
}

bool EdgeController::slotIsRecording(int slot) const {
  return take_.armed(slot);
}

std::string EdgeController::cmdSubscribe(const Json& c) {
  if (phase_ != Phase::InMeeting || movingRooms_) return "Join a settled meeting first.";
  const auto id = static_cast<std::uint32_t>(c.getNumber("participantId"));
  const auto* onValue = c.get("on");
  const bool on = !onValue || onValue->asBool(true);
  const auto it = std::find_if(roster_.begin(), roster_.end(), [&](const auto& p) { return p.id == id; });
  if (it == roster_.end()) return "That participant is not in the meeting.";
  const int slot = static_cast<int>(c.getNumber("slot", 0));
  const auto* current = book_.findByParticipant(id);
  if (!on) {
    if (current && slotIsRecording(current->slot)) {
      return "Stop recording before unsubscribing " + current->displayName + " (their ISO is being recorded).";
    }
  } else if (slot != 0) {
    // A crosspoint take may move this guest or replace an occupant: never
    // under a running ISO on either slot.
    if (current && current->slot != slot && slotIsRecording(current->slot)) {
      return current->displayName + "'s ISO is recording on S" + std::to_string(current->slot) +
             ". Stop recording to move them.";
    }
    if (const auto* occupant = book_.findBySlot(slot);
        occupant && (!occupant->present || occupant->participantId != id) && slotIsRecording(slot)) {
      return "S" + std::to_string(slot) + " is recording " + occupant->displayName + ". Stop recording to replace them.";
    }
  }
  const int height = static_cast<int>(c.getNumber("resolution", 1080));
  const int fps = static_cast<int>(c.getNumber("fps", 0));
  std::vector<SubscriptionAction> actions;
  const auto refusal = book_.request({it->id, it->displayName, it->isMe, it->persistentId}, on, actions, "operator", slot, height, fps);
  applyActions(actions);
  return refusal;
}

std::string EdgeController::cmdSetResolution(const Json& c) {
  const int slot = static_cast<int>(c.getNumber("slot"));
  // A re-subscribe drops the slot's frames for a moment and re-creates its
  // engine regions: never under a running ISO (same rule as the ISO selection).
  if (slotIsRecording(slot)) return "The feed resolution is fixed while this slot's ISO is recording. Stop to change it.";
  std::vector<SubscriptionAction> actions;
  const auto refusal = book_.setHeight(slot, static_cast<int>(c.getNumber("resolution", 1080)), actions);
  zoomGrant_.erase(sourceKey(slot));
  applyActions(actions);
  return refusal;
}

std::string EdgeController::cmdSetFps(const Json& c) {
  const int slot = static_cast<int>(c.getNumber("slot"));
  if (slotIsRecording(slot)) return "The frame rate is fixed while this slot's ISO is recording. Stop to change it.";
  const auto refusal = book_.setFps(slot, static_cast<int>(c.getNumber("fps", 0)));
  // tick() hands the routing to the feed sender, which restarts an SRT feed at the new rate.
  return refusal;
}

std::string EdgeController::cmdUnsubscribeSlot(const Json& c) {
  const int slot = static_cast<int>(c.getNumber("slot"));
  if (slotIsRecording(slot)) return "Stop recording before removing a source that is being recorded.";
  std::vector<SubscriptionAction> actions;
  const auto refusal = book_.unsubscribeSlot(slot, actions);
  applyActions(actions);
  return refusal;
}

std::string EdgeController::cmdIso(const Json& c) {
  if (take_.busy()) return "The ISO selection is fixed while recording. Stop to change it.";
  const auto* onValue = c.get("on");
  return book_.setIso(static_cast<int>(c.getNumber("slot")), !onValue || onValue->asBool(true));
}

void EdgeController::refreshProfile() {
  // Never place names or relay credentials into the public revision.
  Json::Array slots;
  for (const auto& s : book_.selections())
    slots.emplace_back(Json::Array{s.slot, static_cast<double>(s.participantId), s.present,
                                   s.iso, s.height, s.fps});
  auto signature = Json(Json::Array{recordFolder_, recordHeight_, options_.config.videoBitrateMbps,
      options_.config.hardwareEncode, feedModeName(feeds_.mode()), static_cast<double>(feedRevision_),
      engineOn_, rawMediaActive_.value_or(false), movingRooms_, std::move(slots)}).stringify();
  if (signature == profileSignature_) return;
  profileSignature_ = std::move(signature);
  profileRevision_++;
  preflightResult_ = Json();
  markDirty();
}

std::string EdgeController::cmdPreflight(const Json& c) {
  if (take_.busy() || check_.valid()) return "Wait for the current operation.";
  const auto mode = c.getString("mode", "quick");
  if (mode != "quick" && mode != "rehearsal") return "Choose quick or rehearsal.";
  sustained_ = mode == "rehearsal";
  auto plan = readPlan(c, options_.config.plan);
  if (!plan.valid) return "Planned minutes and reserve bytes must be whole nonnegative numbers.";
  if (sustained_ && !plan.minutes) return "Set planned minutes for rehearsal.";
  IsoSessionRequest request;
  if (auto error = prepareRequest(request, plan); !error.empty()) return error;
  if (request.folder.empty()) return "Choose a recording folder.";
  refreshProfile();
  checkRevision_ = profileRevision_;
  checkPlan_ = plan;
  cancelProbe_ = std::make_shared<std::atomic<bool>>(false);
  auto measure = [request = std::move(request), sustained = sustained_, cancel = cancelProbe_]() {
    return checkStorage(request.folder, request.sources.size(), request.writer, request.plan, sustained, *cancel);
  };
  using Task = std::packaged_task<StorageProbe()>;
  auto task = std::make_unique<Task>(std::move(measure));
  auto result = task->get_future();
  auto* work = task.release();
  if (!TrySubmitThreadpoolCallback([](PTP_CALLBACK_INSTANCE, void* context) {
        std::unique_ptr<Task> owner(static_cast<Task*>(context));
        (*owner)();
      }, work, nullptr)) {
    delete work;
    return "Could not start the storage check.";
  }
  preflightResult_ = Json();
  check_ = std::move(result);
  checkId_ = c.getString("id");
  checkSince_ = Clock::now();
  checkAnswered_ = false;
  return {};
}

void EdgeController::pollPreflight() {
  using namespace std::chrono_literals;
  refreshProfile();
  if (!check_.valid()) return;
  if (!checkAnswered_ && (take_.busy() || quit_ || checkRevision_ != profileRevision_ ||
                         Clock::now() - checkSince_ >= (sustained_ ? 45s : 15s))) {
    *cancelProbe_ = true;
    reply(checkId_, "Storage check timed out or settings changed. Check the drive and retry.");
    checkAnswered_ = true;
  }
  if (check_.wait_for(0ms) != std::future_status::ready) return;
  try {
    const auto probe = check_.get();
    const auto& estimate = probe.disk;
    if (checkAnswered_) return;
    const auto ok = estimate.refusal.empty();
    Json::Object report;
    if (estimate.bytesPerSecond) report = estimate.fields();
    report.emplace("configurationRevision", std::to_string(profileRevision_));
    report.emplace("plannedMinutes", static_cast<double>(checkPlan_.minutes));
    report.emplace("requestedReserveBytes", static_cast<double>(checkPlan_.reserveBytes));
    report.emplace("fits", ok);
    report.emplace("mode", probe.sustained ? "rehearsal" : "quick");
    if (probe.sustained) {
      report.emplace("bytesWritten", static_cast<double>(probe.written));
      report.emplace("elapsedMs", static_cast<double>(probe.elapsedMs));
      report.emplace("worstWriteUs", static_cast<double>(probe.worstWriteUs));
      report.emplace("missedDeadlines", static_cast<double>(probe.missed));
      report.emplace("encoderVerified", false);
    }
    std::string evidence = !ok ? estimate.refusal : estimate.warning.empty()
        ? (probe.sustained ? "Sustained write passed." : "Small write and capacity check passed.") : estimate.warning;
    if (probe.sustained && probe.elapsedMs) {
      evidence += " Wrote " + std::to_string(probe.written / probe.elapsedMs) + " kB/s. Slowest write " +
          std::to_string((probe.worstWriteUs + 999) / 1000) + " ms. Missed " + std::to_string(probe.missed) + " deadlines.";
    }
    const std::string action = !ok ? "Check drive access or choose a larger destination."
        : checkPlan_.minutes ? "Rehearse the exact encoder and relay load before production."
                             : "Duration unchecked. Set planned minutes for a production check.";
    Json::Array checks{Json::Object{{"name","storage"}, {"severity", !ok ? "error" :
        estimate.warning.empty() && checkPlan_.minutes ? "pass" : "warning"}, {"evidence", evidence},
        {"action", action}}};
    const auto slots = book_.selections();
    const auto armed = std::count_if(slots.begin(), slots.end(), [](const auto& s) { return s.iso; });
    const auto mode = feeds_.mode();
    const bool combined = mode != FeedMode::Off;
    std::string load = std::to_string(armed) + " ISOs, " +
        (options_.config.hardwareEncode ? "hardware requested" : "software requested");
    if (combined) load += ", " + std::to_string(slots.size()) + " " + (mode == FeedMode::Srt ? "SRT" : "NDI") + " feeds";
    const bool softwareRelay = mode == FeedMode::Srt && feeds_.srt().software;
    const bool keptGpu = mode == FeedMode::Srt && !softwareRelay &&
        srtKeepsGpuForIsos(options_.config.hardwareEncode, static_cast<int>(armed));
    if (mode == FeedMode::Srt)
      load += softwareRelay ? " on CPU" : keptGpu ? " on CPU, keeping the GPU for ISOs" : " with automatic encoding";
    load += ". Encoder capacity unverified.";
    std::string next = "Test this load with generated media. Check each encoder for software fallback.";
    if (combined && slots.size() >= 8 && armed >= 8)
      next = mode == FeedMode::Srt
        ? (softwareRelay || keptGpu ? "Eight-way SRT on CPU is unqualified. Test CPU load and all receivers."
                         : "Eight-way SRT is unqualified. Rehearse CPU relay encoding to reserve hardware for ISOs.")
        : "Eight-way NDI is unqualified. Check for skipped relay frames with all receivers connected.";
    checks.emplace_back(Json::Object{{"name","encoder"}, {"severity","warning"}, {"evidence",load}, {"action",next}});
    report.emplace("checks", std::move(checks));
    preflightResult_ = Json(std::move(report));
    output_(Json(Json::Object{{"type","result"}, {"id",checkId_}, {"ok",ok},
        {"error", estimate.refusal}, {"preflight", preflightResult_}}).stringify(), false);
    publishState(true);
  } catch (const std::exception&) {
    if (!checkAnswered_) reply(checkId_, "Could not measure the recording folder.");
  }
}

std::string EdgeController::prepareRequest(IsoSessionRequest& request, RecordingPlan plan) {
  if (take_.busy()) return "Already recording.";
  if (phase_ != Phase::InMeeting) return "Join a meeting before recording.";
  if (!engineOn_ || !rawMediaActive_.value_or(false) || movingRooms_)
    return "Wait for Zoom raw media to be active in this room before recording.";
  request.plan = plan;
  try {
    request.folder = pathFromUtf8(recordFolder_);
  } catch (const std::exception&) {
    return "Choose a valid recording path.";
  }
  request.prefix = filePrefix_;
  request.meetingId = meetingId_;
  request.nodeName = displayName_;
  request.shmPrefix = engine_.shmPrefix();
  request.writer.videoBitrateMbps = options_.config.videoBitrateMbps;
  request.writer.hardwareEncode = options_.config.hardwareEncode;
  request.writer.height = recordHeight_;
  request.writer.width = recordHeight_ * 16 / 9;
  auto selections = book_.selections();
  std::sort(selections.begin(), selections.end(), [](const auto& a, const auto& b) { return a.slot < b.slot; });
  for (const auto& s : selections) {
    if (!s.iso) continue;
    if (!s.present) return s.displayName + " has left the meeting. Turn their ISO off or remove them before recording.";
    request.sources.push_back({s.slot, slotSourceUuid(s.slot), s.participantId, s.displayName, generations_.at(s.slot), s.fps});
  }
  if (request.sources.empty()) return "Turn on ISO for at least one subscribed source.";
  return {};
}

std::string EdgeController::cmdRecordStart(const Json& command) {
  refreshProfile();
  const auto plan = readPlan(command, options_.config.plan);
  if (!plan.valid) return "Check planned minutes and reserve bytes.";
  if (command.get("configurationRevision") &&
      (command.getString("configurationRevision") != std::to_string(profileRevision_) ||
       !preflightResult_.isObject() || checkPlan_.minutes != plan.minutes || checkPlan_.reserveBytes != plan.reserveBytes))
    return "Settings changed. Repeat preflight.";
  IsoSessionRequest request;
  if (auto error = prepareRequest(request, plan); !error.empty()) return error;
  takePlan_ = plan;
  request.isoRingEpoch = ++isoRingEpoch_;
  GUID guid{};
  if (FAILED(CoCreateGuid(&guid))) return "Could not allocate a recording ID.";
  wchar_t id[40]{};
  StringFromGUID2(guid, id, 40);
  TakeLifecycle::Mask slots = 0;
  for (const auto& s : request.sources) slots |= TakeLifecycle::bit(s.slot);
  char takeId[40]{};
  if (!WideCharToMultiByte(CP_UTF8, 0, id, -1, takeId, sizeof(takeId), nullptr, nullptr))
    return "Could not format the recording ID.";
  if (!take_.open(takeId, slots, steadyNow100ns()))
    return "Could not reserve the requested slots.";
  if (check_.valid() && cancelProbe_) *cancelProbe_ = true;
  if (mediaJob_) mediaJob_->cancel = true;
  recoveryCatalog_ = Json();
  if (cancelScan_) *cancelScan_ = true;
  cancelOpen_ = false;
  request.takeId = take_.key().id;
  armedSources_ = request.sources;
  transitionSince_ = steadyNow100ns();
  std::vector<IsoSourceHealth> pending;
  for (const auto& source : armedSources_) {
    IsoSourceHealth h;
    h.slot = source.slot;
    h.index = static_cast<int>(pending.size()) + 1;
    h.participantId = source.participantId;
    h.displayName = source.displayName;
    h.state = "opening";
    pending.push_back(std::move(h));
  }
  session_.setProgress(std::move(pending));
  recordingWarning_.clear();
  lastTakeDir_.clear();
  lastTakeHealth_.clear();
  diskWarning_.clear();
  startedUtc_.clear();
  operation_ = std::async(std::launch::async, [this, key = take_.key(), request = std::move(request)] {
    try {
      return Completion{key, Work::Open, session_.prepare(request, cancelOpen_)};
    } catch (const std::exception&) {
      session_.cancelPrepared();
      return Completion{key, Work::Open, "Could not prepare the recording destination or writers."};
    }
  });
  return {};
}

void EdgeController::stopTake(const std::string& reason, StopCause cause) {
  const auto action = take_.stop(cause, steadyNow100ns());
  if (action == StopAction::None || action == StopAction::AwaitExisting) return;
  transitionSince_ = take_.stopAt();
  if (!reason.empty()) recordingWarning_ = reason;
  if (action == StopAction::CancelOpen) {
    cancelOpen_ = true;
  } else {
    lastTakeHealth_ = session_.health();
    for (auto& h : lastTakeHealth_) if (h.state != "failed") h.state = "finalizing";
    session_.setProgress(lastTakeHealth_);
    operation_ = std::async(std::launch::async, [this, key = take_.key(), at = take_.stopAt(),
                                                reason = take_.stopReason()] {
      session_.stop(at, reason);
      // Release unused low-fragmentation heap pages between takes only.
      // This hint runs on the drain worker and never decides media success.
      if (session_.released()) {
        HEAP_OPTIMIZE_RESOURCES_INFORMATION trim{HEAP_OPTIMIZE_RESOURCES_CURRENT_VERSION, 0};
        HeapSetInformation(GetProcessHeap(), HeapOptimizeResources, &trim, sizeof(trim));
      }
      return Completion{key, Work::Drain, session_.diskWarning()};
    });
    for (const auto& source : armedSources_) sendIsoDemand(source.slot, 0);
  }
  publishState(true);
}

bool EdgeController::routesStillReady() const {
  if (quit_ || phase_ != Phase::InMeeting || !engineOn_ || movingRooms_ || !rawMediaActive_.value_or(false))
    return false;
  for (const auto& source : armedSources_) {
    const auto* s = book_.findBySlot(source.slot);
    if (!s || !s->iso || !s->present || s->participantId != source.participantId || s->fps != source.constantFps)
      return false;
  }
  return true;
}

void EdgeController::pollTake() {
  if (take_.phase() == TakePhase::Incomplete && take_.busy() && !operation_.valid() && session_.released()) {
    session_.discardFinishedWriters();
    take_.released(take_.key());
    publishState(true);
  }
  using namespace std::chrono_literals;
  if (take_.phase() == TakePhase::Opening && !routesStillReady())
    stopTake("Meeting or routing changed during open.", StopCause::RoutingChanged);
  if (!operation_.valid()) return;
  if (operation_.wait_for(0ms) != std::future_status::ready) {
    // An entire destination can disappear inside a synchronous OS call.
    // Resolve the command budget separately from ownership of that call.
    const bool opening = take_.phase() == TakePhase::Opening;
    const auto budget = opening ? 300'000'000LL : 550'000'000LL;
    if (take_.phase() != TakePhase::Incomplete && steadyNow100ns() - transitionSince_ >= budget) {
      if (opening) stopTake({}, StopCause::OpenFailed);
      take_.finish(take_.key(), false, false);
      recordingWarning_ = "Storage or writer deadline exceeded. Outcome incomplete. Wait for release before recovery.";
      publishState(true);
      for (const auto& id : startIds_) reply(id, recordingWarning_);
      for (const auto& id : stopIds_) reply(id, recordingWarning_);
      startIds_.clear();
      stopIds_.clear();
    }
    return;
  }
  // The session belongs exclusively to the background operation until get().
  auto result = operation_.get();
  if (result.key != take_.key()) return;
  if (result.work == Work::Open) {
    lastTakeDir_ = utf8Path(session_.sessionDir());
    if (result.error.empty() && take_.phase() == TakePhase::Opening && routesStillReady()) {
      for (const auto& s : armedSources_) take_.writer(result.key, s.slot, WriterEvent::Ready);
      if (take_.begin(result.key, steadyNow100ns())) {
        session_.begin(take_.epoch());
        startedUtc_ = session_.startedUtc();
        for (const auto& s : armedSources_) sendIsoDemand(s.slot, isoRingEpoch_);
        lastDiskCheck_ = {};
        publishState(true);
        for (const auto& id : startIds_) reply(id, {});
        startIds_.clear();
        return;
      }
    }
    if (result.error.empty()) {
      stopTake("Recording cancelled before start.", StopCause::RoutingChanged);
      operation_ = std::async(std::launch::async, [this, key = result.key] {
        session_.cancelPrepared();
        return Completion{key, Work::Cancel, "Recording cancelled before start."};
      });
      return;
    }
    if (take_.phase() == TakePhase::Opening) stopTake(result.error, StopCause::OpenFailed);
  }

  const bool drained = result.work == Work::Drain;
  if (drained) {
    lastTakeHealth_ = session_.health();
    for (const auto& h : lastTakeHealth_)
      take_.writer(result.key, h.slot, h.state == "finalized" && h.bytes > 0
          ? WriterEvent::Finalized : WriterEvent::Failed);
    diskWarning_ = result.error;
  }
  session_.discardFinishedWriters();
  if (!session_.released()) result.error = "Writer exit unconfirmed. New takes remain locked.";
  if (take_.phase() == TakePhase::Incomplete) {
    if (session_.released()) take_.released(result.key);
    recordingWarning_ = take_.busy() ? "Release unconfirmed. Keep the take folder for inspection."
                                     : "Operation exceeded its deadline. Inspect the take in Recovery.";
  } else {
    take_.finish(result.key, drained && result.error.empty(), session_.released());
  }
  if (take_.phase() == TakePhase::Incomplete && result.error.empty())
    result.error = "Recording stopped. Some ISO files did not finalize. Check Record.";
  if (!result.error.empty() && recordingWarning_.empty()) recordingWarning_ = result.error;
  if (drained && takePlan_.minutes && recordingWarning_.empty() &&
      (take_.stopAt() - take_.epoch()) / 10000 < static_cast<std::int64_t>(takePlan_.minutes * 60000))
    recordingWarning_ = "Stopped before the planned duration. Check the take before handoff.";
  publishState(true);
  if (!drained) {
    for (const auto& id : startIds_) reply(id, result.error);
    startIds_.clear();
  }
  for (const auto& id : stopIds_) reply(id, result.error);
  stopIds_.clear();
}

// ---------------------------------------------------------------------------
// Engine
// ---------------------------------------------------------------------------

void EdgeController::fail(const std::string& message) {
  endTransmission();
  waitingRoom_ = false;
  movingRooms_ = awaitingArrival_ = false;
  core::nativeLogf("[edge] failed: %s\n", message.c_str());
  lastError_ = message;
  if (take_.busy()) stopTake("Stopped: " + message);
  stopEngine();
  pendingJoin_.reset();
  phase_ = Phase::Failed;
  phaseSince_ = Clock::now();
  roster_.clear();
  rosterKnown_ = false;
  book_.clear();
  zoomGrant_.clear();
  markDirty();
}

void EdgeController::endTransmission() {
  if (!engine_.running()) return;
  for (const auto* line : kEndTransmission) {
    if (!engine_.send(line)) {
      stopEngine();
      return;
    }
  }
}

void EdgeController::stopEngine() {
  engine_.stop();
  comms_.reset();  // a stopped engine runs no talkback
}

std::string EdgeController::cmdComms(const std::string& cmd, const Json& c) {
  const bool inMeeting = phase_ == Phase::InMeeting && engine_.running();
  if ((cmd == "comms-key" || cmd == "comms-latch" || cmd == "comms-assign" || cmd == "comms-tone") &&
      c.get("on") && c.get("on")->asBool() && (movingRooms_ ||
        std::any_of(book_.selections().begin(), book_.selections().end(), [](const auto& s) { return !s.present; })))
    return "Confirm or clear uncertain guest assignments on Routing before using talkback.";
  const auto result = buildCommsEngineLine(cmd, c, inMeeting, comms_ ? &*comms_ : nullptr);
  if (!result.error.empty()) return result.error;
  // No engine, no keys: a release with nothing running is already true.
  if (!engine_.running()) return {};
  if (!engine_.send(result.engineLine)) return "Could not send the comms command to the Zoom engine.";
  return {};
}

std::string EdgeController::sourceKey(int slot) const {
  const auto it = generations_.find(slot);
  return mediaUuid(slotSourceUuid(slot), it == generations_.end() ? 0 : it->second);
}

std::string EdgeController::cmdConfirm(const Json& c) {
  const auto slotNumber = c.getNumber("slot"), candidateNumber = c.getNumber("candidateId");
  if (slotNumber < 1 || slotNumber > book_.cap() || slotNumber != std::floor(slotNumber) ||
      candidateNumber < 1 || candidateNumber > UINT32_MAX || candidateNumber != std::floor(candidateNumber))
    return "Choose a held slot and a current guest.";
  const auto slot = static_cast<int>(slotNumber);
  const auto candidate = static_cast<std::uint32_t>(candidateNumber);
  if (phase_ != Phase::InMeeting || movingRooms_ || !rawMediaActive_.value_or(false) || !engineOn_ ||
      (take_.busy() && take_.phase() != TakePhase::Recording)) return "Wait for a settled room and active media.";
  if (!c.get("takeId") || !c.get("takeId")->isString() ||
      c.getString("takeId") != (take_.busy() ? take_.key().id : "") ||
      c.getString("rosterRevision") != std::to_string(rosterRevision_))
    return "Take or roster changed. Review the current guests.";
  if (confirm_) return "Another confirmation is awaiting the engine.";
  auto next = book_;
  std::vector<SubscriptionAction> actions;
  auto error = next.confirm(slot, candidate, rosterEntries(), actions);
  if (!error.empty()) return error;
  generations_[slot] = ++generation_;
  confirm_ = Confirmation{c.getString("id"), c.getString("takeId"), sourceKey(slot), slot, candidate,
                          rosterRevision_, Clock::now()};
  sendSubscribe(slot, candidate);
  markDirty();
  return {};
}

void EdgeController::pollConfirmation(const modules::ZoomEngineEvent* ack) {
  if (!confirm_) return;
  auto pending = *confirm_;
  const bool valid = !quit_ && phase_ == Phase::InMeeting && !movingRooms_ && engineOn_ &&
      rawMediaActive_.value_or(false) && pending.revision == rosterRevision_ &&
      pending.takeId == (take_.busy() ? take_.key().id : "") &&
      (!take_.busy() || take_.phase() == TakePhase::Recording) &&
      Clock::now() - pending.at < std::chrono::seconds(5) && sourceKey(pending.slot) == pending.uuid;
  if (valid && (!ack || ack->sourceUuid != pending.uuid || ack->participantId != pending.candidate)) return;
  confirm_.reset();
  std::vector<SubscriptionAction> actions;
  const auto error = valid ? book_.confirm(pending.slot, pending.candidate, rosterEntries(), actions)
                           : "Mapping unconfirmed or stale. The recording gap remains open.";
  if (!error.empty()) {
    if (engine_.running()) (void)engine_.send(modules::buildZoomEngineUnsubscribeCommand(pending.uuid));
    reply(pending.commandId, error);
  } else {
    holdStart_.erase(pending.slot);
    if (slotIsRecording(pending.slot)) {
      session_.rebind(pending.slot, pending.candidate, generations_.at(pending.slot));
      sendIsoDemand(pending.slot, isoRingEpoch_);
    }
    ++rosterRevision_;
    output_(Json(Json::Object{{"type","result"}, {"id",pending.commandId}, {"ok",true},
        {"bindingGeneration", static_cast<double>(generations_.at(pending.slot))}}).stringify(), false);
  }
  publishState(true);
}

void EdgeController::interruptRoutes() {
  endTransmission();
  ++rosterRevision_;
  std::vector<SubscriptionAction> actions;
  book_.interrupt("room-change", actions);
  applyActions(actions);
  rosterKnown_ = false;
  roster_.clear();
  received_.clear();
}

void EdgeController::sendSubscribe(int slot, std::uint32_t participantId) {
  modules::ZoomEngineSubscribeCommand command;
  command.sourceUuid = sourceKey(slot);
  command.participantId = participantId;
  // 1080p unless the operator explicitly chose 720p/360p for this slot.
  const auto* selection = book_.findBySlot(slot);
  command.resolution = static_cast<std::uint32_t>(engineResolutionForHeight(selection ? selection->height : 1080));
  (void)engine_.send(modules::buildZoomEngineSubscribeCommand(command));
  command.isolateAudio = true;  // this participant's own audio, before any mix
  (void)engine_.send(modules::buildZoomEngineSubscribeAudioCommand(command));
}

void EdgeController::sendUnsubscribe(int slot) {
  sendIsoDemand(slot, 0);
  (void)engine_.send(modules::buildZoomEngineUnsubscribeCommand(sourceKey(slot)));
  received_.erase(sourceKey(slot));
  zoomGrant_.erase(sourceKey(slot));
}

void EdgeController::sendIsoDemand(int slot, std::uint32_t epoch) {
  Json::Object object{{"cmd", "iso_video"}, {"source_uuid", sourceKey(slot)}, {"epoch", static_cast<double>(epoch)}};
  (void)engine_.send(Json(std::move(object)).stringify());
}

void EdgeController::applyActions(const std::vector<SubscriptionAction>& actions) {
  for (const auto& action : actions) {
    core::nativeLogf("[subscriptions] %s slot %d participant %u (%s)\n",
                     action.kind == SubscriptionAction::Kind::Subscribe ? "subscribe" : "unsubscribe", action.slot,
                     action.participantId, action.reason.c_str());
    if (action.kind == SubscriptionAction::Kind::Subscribe) {
      holdStart_.erase(action.slot);
      generations_[action.slot] = ++generation_;
      sendSubscribe(action.slot, action.participantId);
    } else {
      if (const auto* held = book_.findBySlot(action.slot); held && !held->present) {
        holdStart_[action.slot] = Clock::now();
        endTransmission();
        if (take_.phase() == TakePhase::Recording && slotIsRecording(action.slot))
          session_.hold(action.slot, action.reason);
      }
      sendUnsubscribe(action.slot);
    }
  }
  if (!actions.empty()) { ++rosterRevision_; markDirty(); }
}

void EdgeController::resubscribeAll() {
  for (const auto& s : book_.selections()) {
    if (!s.present) continue;
    sendSubscribe(s.slot, s.participantId);
    if (take_.phase() == TakePhase::Recording && slotIsRecording(s.slot)) sendIsoDemand(s.slot, isoRingEpoch_);
  }
}

std::string EdgeController::cmdEngine(const Json& c) {
  const auto* onValue = c.get("on");
  const bool on = !onValue || onValue->asBool(true);
  if (!on && take_.busy()) return "Stop recording before turning the engine off (the ISOs would go black).";
  engineOn_ = on;
  if (phase_ != Phase::InMeeting) return {};  // applies when the node is next in a meeting
  // On: (re)request raw data; asks the host for record permission when this
  // account lacks it. Toggling Off then On is the operator's re-request after a
  // breakout move or a denied grant.
  (void)engine_.send(on ? modules::buildZoomEngineStartMediaCommand() : std::string(R"({"cmd":"stop_media"})"));
  return {};
}

std::string EdgeController::cmdSetFeeds(const Json& c) {
  FeedMode mode = feeds_.mode();
  if (c.get("mode") && !parseFeedMode(c.getString("mode"), mode)) return "Feed mode must be off, ndi or srt.";
  SrtSettings srt = feeds_.srt();
  if (c.get("srtHost")) srt.host = trimCopy(c.getString("srtHost"));
  auto integer = [&c](const char* key, int lo, int hi, int& field) {
    const auto* value = c.get(key);
    if (!value) return true;
    const auto n = value->asNumber(-1);
    if (!value->isNumber() || !(n >= lo && n <= hi) || n != static_cast<int>(n)) return false;
    field = static_cast<int>(n);
    return true;
  };
  if (!integer("srtBasePort", 1024, 65528, srt.basePort)) return "Use a base port from 1024 to 65528.";
  if (!integer("srtLatencyMs", 20, 8000, srt.latencyMs)) return "Use 20 to 8000 ms of SRT latency.";
  if (const auto* software = c.get("srtSoftware")) {
    if (!software->isBool()) return "Choose automatic or software SRT encoding.";
    srt.software = software->asBool();
  }
  if (const auto* passphrase = c.get("srtPassphrase")) {
    if (!passphrase->isString()) return "SRT passphrase must be a string.";
    srt.passphrase = c.getString("srtPassphrase");  // never logged, never in state
  }
  if (mode != FeedMode::Srt && (c.get("srtHost") || c.get("srtPassphrase") || c.get("srtSoftware")))
    return "Apply SRT settings in SRT mode.";
  const auto result = feeds_.configure(mode, srt, displayName_);
  if (result.empty()) ++feedRevision_;
  return result;
}

std::string EdgeController::cmdRecordFormat(const Json& c) {
  if (take_.busy()) return "Stop recording before changing the record format.";
  const int height = static_cast<int>(c.getNumber("height", recordHeight_));
  if (height != 1080 && height != 720) return "Record resolution must be 1080 or 720.";
  // The frame rate moved to each routed slot (owner 2026-11-09): set-fps.
  if (c.getNumber("fps", 0) != 0) return "The frame rate is set per slot now (set-fps), not on the record format.";
  recordHeight_ = height;
  return {};
}

void EdgeController::handleNotice(const EngineNotice& notice) {
  if (notice.generation != engine_.generation()) return;  // a retired engine
  if (notice.kind == EngineNotice::Kind::Exited) {
    waitingRoom_ = false;
    movingRooms_ = awaitingArrival_ = false;
    if (phase_ == Phase::Leaving) {
      phase_ = Phase::Idle;
      stopEngine();
    } else if (phase_ != Phase::Idle && phase_ != Phase::Failed) {
      fail("The Zoom engine stopped unexpectedly (" + notice.reason + ").");
    }
    markDirty();
    return;
  }
  lastEngineLine_ = Clock::now();
  if (notice.comms) {
    if (engine_.running()) {
      comms_ = commsStateForNode(*notice.comms);
      markDirty();
    }
    return;
  }
  const auto& e = notice.event;
  using K = modules::ZoomEngineEventKind;
  switch (e.kind) {
    case K::AuthOk:
      if (phase_ == Phase::Authenticating && pendingJoin_) {
        modules::ZoomEngineJoinCommand join;
        join.meetingId = pendingJoin_->meetingId;
        join.passcode = pendingJoin_->passcode;
        join.displayName = pendingJoin_->displayName;
        join.onBehalfToken = pendingJoin_->onBehalfToken;
        join.userZak = pendingJoin_->userZak;
        join.appPrivilegeToken = pendingJoin_->appPrivilegeToken;
        join.endOtherMeeting = pendingJoin_->endOtherMeeting;
        auto line = modules::buildZoomEngineJoinCommand(join);
        // Edge delta (zoom-engine README): join camera-off with our mic muted.
        line.insert(line.size() - 1, ",\"capture_only\":true");
        pendingJoin_.reset();  // tokens leave this process's memory as soon as they are sent
        phase_ = Phase::Joining;
        phaseSince_ = Clock::now();
        if (!engine_.send(line)) fail("Could not send the join command to the Zoom engine.");
      }
      break;
    case K::AuthFail:
      fail("Zoom Meeting SDK authentication failed" +
           (e.sdkCode ? " (code " + std::to_string(*e.sdkCode) + ")" : std::string()) +
           ". Sign in with Zoom again, or check COREVIDEO_ZOOM_SDK_JWT.");
      break;
    case K::WaitingRoom:
      // Zoom is still working on the join: the host has to admit this node.
      // The join timeout stops here; Leave cancels (Pro #1371).
      if (phase_ == Phase::Joining && !waitingRoom_) {
        waitingRoom_ = true;
        core::nativeLogf("[meeting] in the waiting room; waiting for the host to admit this node\n");
        markDirty();
      }
      break;
    case K::Joined:
      waitingRoom_ = false;
      if (movingRooms_) core::nativeLogf("[meeting] arrived after a room move; re-arming\n");
      movingRooms_ = awaitingArrival_ = false;
      phase_ = Phase::InMeeting;
      phaseSince_ = Clock::now();
      // Engine On: ask for raw data now. If this account may not record, the
      // engine asks the host and re-arms by itself when the host allows it.
      if (engineOn_) (void)engine_.send(modules::buildZoomEngineStartMediaCommand());
      break;
    case K::Left:
      if (movingRooms_ && phase_ == Phase::InMeeting) {
        // A breakout-room move (or a reconnect) is reported as left + joined.
        // Retain the take but freeze delivery until explicit confirmation.
        core::nativeLogf("[meeting] moving rooms: keeping engine, slots and take\n");
        // The arrival timeout runs from here, keyed on this flag (not on the
        // rawMedia reason string, which later engine events overwrite).
        awaitingArrival_ = true;
        movingSince_ = Clock::now();
        roster_.clear();
        rosterKnown_ = false;
        received_.clear();
        rawMediaActive_ = false;
        rawMediaReason_ = "moving_rooms";
        interruptRoutes();
        break;
      }
      movingRooms_ = awaitingArrival_ = false;
      waitingRoom_ = false;
      endTransmission();
      if (take_.busy()) stopTake("Stopped because the meeting ended or this node was removed.");
      // A failed join is followed by `left`; keep the engine's specific reason
      // (live 2026-11-09: "does not admit anonymous apps" was overwritten).
      if (phase_ == Phase::InMeeting) lastError_ = "The meeting ended or this node was removed from it.";
      if (phase_ != Phase::Failed) phase_ = Phase::Idle;
      roster_.clear();
      rosterKnown_ = false;
      book_.clear();
      zoomGrant_.clear();
      received_.clear();
      stopEngine();
      break;
    case K::Participants: {
      if (movingRooms_) break;
      auto previous = rosterEntries();
      roster_ = e.participants;
      if (previous != rosterEntries()) ++rosterRevision_;
      rosterKnown_ = true;
      std::vector<SubscriptionAction> actions;
      book_.applyRoster(rosterEntries(), actions);
      applyActions(actions);
      break;
    }
    case K::ActiveSpeaker:
      break;  // talking flags arrive with the roster
    case K::Frame:
      if (e.width && e.height && std::any_of(book_.selections().begin(), book_.selections().end(),
          [&](const auto& route) { return route.present && sourceKey(route.slot) == e.sourceUuid; }))
        received_[e.sourceUuid] = {e.width, e.height, Clock::now()};
      break;
    case K::RawMediaStatus: {
      const bool wasActive = rawMediaActive_.value_or(false);
      rawMediaActive_ = e.rawMediaActive;
      rawMediaReason_ = e.message;
      // The engine forgets every subscription when raw media stops (Engine
      // Off, a room move, a lost grant). Re-send the routing when it returns.
      if (e.rawMediaActive && !wasActive) resubscribeAll();
      break;
    }
    case K::Error: {
      const bool joinFailure = e.message.rfind("join_failed", 0) == 0 || e.message.rfind("meeting_failed", 0) == 0 ||
                               e.message == "invalid_meeting_id" || e.stage == "join";
      if (joinFailure && (phase_ == Phase::Joining || phase_ == Phase::Authenticating)) {
        canEndOtherSession_ = e.message == "join_failed: account-busy-elsewhere";
        fail(joinFailureText(e.message));
      } else if (e.message.rfind("meeting_failed", 0) == 0 && phase_ == Phase::InMeeting) {
        fail("Zoom ended the meeting connection: " + joinFailureText(e.message));
      } else {
        std::string text = e.stage.empty() ? e.message : e.stage + ": " + (e.message.empty() ? "error" : e.message);
        if (warnings_.size() < 20 && std::find(warnings_.begin(), warnings_.end(), text) == warnings_.end())
          warnings_.push_back(text);
      }
      break;
    }
    case K::Debug:
      if (e.stage == "binding_ready") { pollConfirmation(&e); break; }
      if (notice.meetingStatus && (*notice.meetingStatus == kStatusJoinBreakout ||
                                   *notice.meetingStatus == kStatusLeaveBreakout ||
                                   *notice.meetingStatus == kStatusReconnecting)) {
        if (!movingRooms_) core::nativeLogf("[meeting] room move / reconnect (status %d)\n", *notice.meetingStatus);
        if (!movingRooms_) interruptRoutes();
        movingRooms_ = true;
        movingSince_ = Clock::now();
        break;
      }
      // What the SDK agreed to for a slot's subscription. The engine falls
      // back 1080p -> 720p -> 360p when subscribe() refuses a tier; without
      // this the operator could not tell an SDK refusal from Zoom choosing to
      // send 720p on a granted 1080p subscription.
      if (e.sourceUuid.rfind("edge-s", 0) == 0 &&
          (e.stage == "video_subscribe" || e.stage == "video_resolution_downgraded" ||
           e.stage == "video_subscribe_failed_all")) {
        core::nativeLogf("[zoom-subscribe] %s %s code=%d resolution=%d requested=%d actual=%d\n", e.sourceUuid.c_str(),
                         e.stage.c_str(), e.sdkCode.value_or(-1), e.resolution.value_or(-1),
                         e.requestedResolution.value_or(-1), e.actualResolution.value_or(-1));
        auto& grant = zoomGrant_[e.sourceUuid];
        if (e.stage == "video_subscribe") {
          if (e.sdkCode.value_or(-1) == 0 && e.resolution) {
            grant.grantedHeight = heightForEngineResolution(*e.resolution);
            grant.failed = false;
          } else if (e.sdkCode && e.resolution) {
            grant.lastRefusedHeight = heightForEngineResolution(*e.resolution);
            grant.lastRefusedCode = *e.sdkCode;
          }
        } else if (e.stage == "video_subscribe_failed_all") {
          grant.failed = true;
          grant.grantedHeight = 0;
        }
        break;
      }
      return;
    default:
      return;  // ping: liveness only, no state change
  }
  markDirty();
}

std::string EdgeController::startMediaJob(const Json& command) {
  if (take_.busy()) return "Wait for recording to finish.";
  if (scan_.valid() || (mediaJob_ && !mediaJob_->done)) return "Wait for the current job.";
  const auto expected = command.getString("takeId");
  const auto* rows = recoveryCatalog_.get("takes");
  if (!rows || expected.empty()) return "Refresh and select a take first.";
  const Json* selected = nullptr;
  for (const auto& row : rows->asArray()) {
    if (row.getString("takeId") != expected) continue;
    if (selected) return "Multiple takes have this ID. Check the original folder.";
    selected = &row;
  }
  if (!selected || selected->getString("status") == "identity-conflict" ||
      selected->getString("status") == "unavailable") return "Take unavailable. Check the drive and refresh.";
  const auto destination = command.getString("destination");
  const bool backup = command.getString("cmd") == "backup-take";
  if (backup && selected->getString("status") != "closed") return "Only a closed take can be backed up. Inspect recovery first.";
  if ((backup || command.getString("cmd") == "recover-copy") && (destination.empty() || destination.size() > 4096))
    return "Select a destination for the copy.";
  if (command.getString("cmd") == "verify-take" && command.get("destination"))
    return "Verification cannot write to a destination.";
  auto job = std::make_shared<RecoveryJob>(std::to_string(++mediaSequence_), *selected, destination, backup);
  if (!RecoveryJob::submit(job)) return "Could not launch media job.";
  mediaJob_ = std::move(job);
  mediaRunning_ = true;
  return {};
}

std::string EdgeController::startScan(const std::string& id, const std::string& root) {
  if (take_.busy()) return "Wait for the current take to finish.";
  if (scan_.valid()) return "A recovery scan is already in progress.";
  if (mediaJob_ && !mediaJob_->done) return "Wait for the current media job.";
  recoveryCatalog_ = Json();
  // The task holds no controller references. A stalled volume cannot delay
  // recording, shutdown or a command result. Only one scan can be outstanding.
  using Task = std::packaged_task<Json()>;
  auto cancel = std::make_shared<std::atomic<bool>>(false);
  auto pending = std::make_unique<Task>([root, cancel] {
    return scanRecovery(TakeJournal::defaultIndex(), pathFromUtf8(root), *cancel);
  });
  auto future = pending->get_future();
  auto* work = pending.release();
  if (!TrySubmitThreadpoolCallback([](PTP_CALLBACK_INSTANCE, void* context) {
        std::unique_ptr<Task> owner(static_cast<Task*>(context));
        (*owner)();
      }, work, nullptr)) {
    delete work;
    return "Could not start a recovery scan.";
  }
  scanRequest_ = id;
  scanSince_ = Clock::now();
  scanAnswered_ = false;
  cancelScan_ = std::move(cancel);
  scan_ = std::move(future);
  return {};
}

void EdgeController::pollScan() {
  using namespace std::chrono_literals;
  if (!scan_.valid()) return;
  if (!scanAnswered_ && (*cancelScan_ || Clock::now() - scanSince_ >= 45s)) {
    *cancelScan_ = true;
    reply(scanRequest_, "Recovery scan interrupted. Retry when idle and the drive is available.");
    scanAnswered_ = true;
  }
  if (scan_.wait_for(0ms) != std::future_status::ready) return;
  cancelScan_.reset();
  try {
    auto catalog = scan_.get();
    if (!scanAnswered_) {
      auto catalogData = catalog.asObject();
      auto entries = catalogData.at("takes").asArray();
      for (auto& item : entries) {
        if (!item.getString("takeId").empty()) continue;
        auto entry = item.asObject();
        entry["takeId"] = "inspection-" + std::to_string(++mediaSequence_);
        item = Json(std::move(entry));
      }
      catalogData["takes"] = Json(std::move(entries));
      catalog = Json(std::move(catalogData));
      recoveryCatalog_ = catalog;
      auto line = Json(Json::Object{{"type","result"}, {"id", scanRequest_}, {"ok", true},
                                    {"recovery", std::move(catalog)}}).stringify();
      if (line.size() > 1024 * 1024) reply(scanRequest_, "Too many items. Select a single take folder.");
      else output_(std::move(line), false);
    }
  } catch (const std::exception&) {
    if (!scanAnswered_) reply(scanRequest_, "Recovery scan failed. Check the selected folder.");
  }
}

void EdgeController::tick() {
  pollConfirmation();
  pollPreflight();
  pollScan();
  if (mediaRunning_) {
    if (mediaJob_->done) mediaRunning_ = false;
    markDirty();
  }
  const auto now = Clock::now();
  if (phase_ == Phase::Authenticating && now - phaseSince_ > kAuthTimeout) {
    fail("Timed out waiting for Zoom Meeting SDK authentication.");
  } else if (phase_ == Phase::Joining && !waitingRoom_ && now - phaseSince_ > kJoinTimeout) {
    fail("Timed out waiting for the Zoom meeting join result.");
  } else if (movingRooms_ && !awaitingArrival_ && now - movingSince_ > std::chrono::seconds(30)) {
    // The SDK announced a move / reconnect that never disconnected us: done.
    movingRooms_ = false;
    markDirty();
  } else if (awaitingArrival_ && now - movingSince_ > kRoomMoveTimeout) {
    // Left for a room move but never arrived anywhere: it was a real leave.
    movingRooms_ = awaitingArrival_ = false;
    endTransmission();
    if (take_.busy()) stopTake("Stopped because the node never arrived in the new room.");
    lastError_ = "Zoom moved this node but it never arrived in a room.";
    phase_ = Phase::Idle;
    roster_.clear();
    book_.clear();
    zoomGrant_.clear();
    stopEngine();
    markDirty();
  } else if (phase_ == Phase::Leaving && now - phaseSince_ > std::chrono::seconds(10)) {
    stopEngine();
    phase_ = Phase::Idle;
    markDirty();
  }
  pollTake();
  if (take_.busy()) markDirty();
  if (take_.phase() == TakePhase::Recording) {
    const bool probe = now - lastDiskCheck_ > std::chrono::seconds(5);
    if (probe) lastDiskCheck_ = now;
    session_.pollStorage(probe);
    diskWarning_ = session_.diskWarning();
    for (const auto& h : session_.health())
      if (h.state == "failed") take_.writer(take_.key(), h.slot, WriterEvent::Failed);
    if (take_.needsStop()) stopTake("All ISO writers failed.", StopCause::AllFailed);
  }
  if (phase_ == Phase::InMeeting) markDirty();  // "receiving" ages
  // Monitor previews follow the routing.
  std::vector<PreviewSlot> previewSlots;
  if (phase_ == Phase::InMeeting && engine_.running()) {
    for (const auto& s : book_.selections()) if (s.present) previewSlots.push_back({s.slot, sourceKey(s.slot), s.participantId});
  }
  preview_.setSlots(engine_.shmPrefix(), std::move(previewSlots));
  // Live feeds to Pro follow the routing too (only while a mode is on).
  std::vector<FeedSlotSpec> feedSlots;
  if (phase_ == Phase::InMeeting && engine_.running()) {
    for (const auto& s : book_.selections()) if (s.present)
      feedSlots.push_back({s.slot, sourceKey(s.slot), s.participantId, s.displayName, s.fps});
  }
  // Automatic SRT leaves the GPU encoder sessions to hardware ISOs (issue #14).
  // Held while a take runs: arming is fixed then, and a switch restarts feeds.
  if (!take_.busy()) {
    const auto& selections = book_.selections();
    const auto armed = std::count_if(selections.begin(), selections.end(), [](const auto& s) { return s.iso; });
    feeds_.keepGpuForIsos(srtKeepsGpuForIsos(options_.config.hardwareEncode, static_cast<int>(armed)));
  }
  feeds_.setSlots(engine_.shmPrefix(), std::move(feedSlots));
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

void EdgeController::publishState(bool force) {
  const auto now = Clock::now();
  const auto interval = take_.busy() ? std::chrono::milliseconds(500) : std::chrono::milliseconds(250);
  if (!force && (!dirty_ || now - lastPublish_ < interval)) return;
  dirty_ = false;
  lastPublish_ = now;
  output_(buildState().stringify(), true);
}

Json EdgeController::buildState() const {
  Json::Object state{
      {"type", "state"},
      {"seq", static_cast<double>(++stateSeq_)},
      {"version", EDGE_VERSION},
      {"engineKind", options_.fakeEngine ? "fake" : "zoom"},
      {"phase", phaseName(phase_)},
      {"displayName", displayName_},
      {"maxSubscriptions", book_.cap()},
      {"recordFolder", recordFolder_},
      {"filePrefix", filePrefix_},
  };
#ifdef EDGE_STALL_LAB
  // Windows may retain free pages. Compare live default heap allocations
  // with commit and process private bytes only between synthetic takes.
  if (!take_.busy()) {
    HEAP_SUMMARY summary{};
    summary.cb = sizeof(summary);
    if (HeapSummary(GetProcessHeap(), 0, &summary))
      state.emplace("labHeap", Json::Object{{"allocated", static_cast<double>(summary.cbAllocated)},
                                           {"committed", static_cast<double>(summary.cbCommitted)}});
  }
#endif
  state.emplace("capabilities", Json::Object{{"recordingLifecycle", 1}, {"recoveryCatalog", 1}, {"mediaJobs", 1}, {"storagePlan", 1}, {"confirmRebind", 1}, {"sustainedStorage", 1}, {"markers", 1}, {"backup", 1}});
  state.emplace("rosterRevision", std::to_string(rosterRevision_));
  const auto& defaults = options_.config.plan;
  state.emplace("storagePlan", Json::Object{{"plannedMinutes", static_cast<double>(defaults.minutes)},
      {"reserveBytes", static_cast<double>(defaults.reserveBytes)}, {"valid", defaults.valid},
      {"configurationRevision", std::to_string(profileRevision_)}});
  if (preflightResult_.isObject()) state.emplace("preflight", preflightResult_);
  if (mediaJob_) state.emplace("mediaJob", mediaJob_->state());
  state.emplace("engineOn", engineOn_);
  {
    const auto srt = feeds_.srt();
    Json::Object feeds{{"mode", feedModeName(feeds_.mode())}};
    feeds.emplace("srtSoftware", srt.software);
    feeds.emplace("srtReservedForIsos", feeds_.mode() == FeedMode::Srt && !srt.software && feeds_.keepingGpuForIsos());
    if (!srt.host.empty()) {
      feeds.emplace("srtHost", srt.host);
      feeds.emplace("srtBasePort", static_cast<double>(srt.basePort));
      feeds.emplace("srtLatencyMs", static_cast<double>(srt.latencyMs));
      feeds.emplace("srtEncrypted", !srt.passphrase.empty());
    }
    Json::Array slots;
    for (const auto& h : feeds_.health()) {
      Json::Object row{{"slot", h.slot}, {"target", h.target}, {"state", h.state},
                       {"framesSent", static_cast<double>(h.framesSent)},
                       {"framesSkipped", static_cast<double>(h.framesSkipped)},
                       {"audioSeconds", static_cast<double>(h.audioSeconds)}};
      if (h.receivers >= 0) row.emplace("receivers", h.receivers);
      if (feeds_.mode() == FeedMode::Srt) {
        row.emplace("connected", h.connected);
        row.emplace("discardedAudioFrames", static_cast<double>(h.audioDiscarded));
        row.emplace("droppedVideoSlots", static_cast<double>(h.videoSlotsDropped));
        if (h.connected && !h.encoder.empty()) row.emplace("encoder", h.encoder);
      }
      if (!h.error.empty()) row.emplace("error", h.error);
      slots.emplace_back(std::move(row));
    }
    feeds.emplace("slots", Json(std::move(slots)));
    state.emplace("feeds", Json(std::move(feeds)));
  }
  if (movingRooms_) state.emplace("movingRooms", true);
  if (waitingRoom_ && phase_ == Phase::Joining) state.emplace("waitingRoom", true);
  if (comms_) state.emplace("comms", *comms_);
  state.emplace("recordFormat", Json(Json::Object{{"width", static_cast<double>(recordHeight_ * 16 / 9)},
                                                  {"height", static_cast<double>(recordHeight_)}}));
  if (!lastError_.empty()) state.emplace("error", lastError_);
  if (canEndOtherSession_) state.emplace("canEndOtherSession", true);
  if (!meetingId_.empty() && phase_ != Phase::Idle) state.emplace("meetingId", meetingId_);
  if (!options_.configPath.empty()) state.emplace("configPath", options_.configPath);
  if (!options_.configErrors.empty()) {
    Json::Array errors;
    for (const auto& e : options_.configErrors) errors.emplace_back(e);
    state.emplace("configErrors", Json(std::move(errors)));
  }
  if (!book_.configWarning().empty()) state.emplace("configWarning", book_.configWarning());
  if (!warnings_.empty()) {
    Json::Array list;
    for (const auto& w : warnings_) list.emplace_back(w);
    state.emplace("engineWarnings", Json(std::move(list)));
  }
  if (phase_ == Phase::InMeeting && lastEngineLine_ != Clock::time_point{} &&
      Clock::now() - lastEngineLine_ > kEngineSilence) {
    state.emplace("engineSilentMs", static_cast<double>(msSince(lastEngineLine_)));
  }
  if (rawMediaActive_) {
    Json::Object raw{{"active", *rawMediaActive_}};
    if (!rawMediaReason_.empty()) raw.emplace("reason", rawMediaReason_);
    state.emplace("rawMedia", Json(std::move(raw)));
  }

  // Participants: the roster as the SDK reports it, joined with this node's
  // subscriptions and the resolution actually being received.
  const auto previewMeasures = preview_.measures();
  if (!preview_.dir().empty()) state.emplace("previewDir", utf8Path(preview_.dir()));
  Json::Array participants;
  for (const auto& p : roster_) {
    Json::Object row{
        {"id", static_cast<double>(p.id)},
        {"name", p.displayName},
        {"videoOn", p.hasVideo},
        {"talking", p.isTalking},
        {"muted", p.isMuted},
        {"host", p.isHost},
    };
    if (p.isMe) row.emplace("self", true);
    if (const auto* s = book_.findByParticipant(p.id)) {
      row.emplace("slot", s->slot);
      row.emplace("iso", s->iso);
      const auto r = received_.find(sourceKey(s->slot));
      if (r != received_.end()) {
        Json::Object rec{{"width", static_cast<double>(r->second.width)},
                         {"height", static_cast<double>(r->second.height)},
                         {"msSinceFrame", static_cast<double>(msSince(r->second.at))},
                         {"receiving", Clock::now() - r->second.at < kReceivingWindow}};
        if (const auto m = previewMeasures.find(s->slot); m != previewMeasures.end()) {
          if (m->second.fpsX100 >= 0) rec.emplace("fps", m->second.fpsX100 / 100.0);
          if (m->second.hasAudio) rec.emplace("audioDb", m->second.audioPeakDbX100 / 100.0);
        }
        row.emplace("received", Json(std::move(rec)));
      }
    }
    participants.emplace_back(std::move(row));
  }
  if (rosterKnown_) state.emplace("participants", Json(std::move(participants)));

  Json::Array selections;
  for (const auto& s : book_.selections()) {
    Json::Object row{{"slot", s.slot}, {"participantId", static_cast<double>(s.participantId)},
                     {"name", s.displayName}, {"present", s.present}, {"iso", s.iso},
                     {"fromConfig", s.fromConfig}, {"resolution", s.height}, {"fps", s.fps}};
    if (s.present) row.emplace("bindingGeneration", static_cast<double>(generations_.at(s.slot)));
    else {
      row.emplace("confirmationRequired", true);
      row.emplace("gapReason", s.gapReason);
      if (const auto it = holdStart_.find(s.slot); it != holdStart_.end())
        row.emplace("gapMs", static_cast<double>(msSince(it->second)));
    }
    if (const auto g = zoomGrant_.find(sourceKey(s.slot)); g != zoomGrant_.end()) {
      Json::Object zoom;
      if (g->second.grantedHeight) zoom.emplace("granted", g->second.grantedHeight);
      if (g->second.lastRefusedHeight) {
        zoom.emplace("refused", g->second.lastRefusedHeight);
        zoom.emplace("refusedCode", g->second.lastRefusedCode);
      }
      if (g->second.failed) zoom.emplace("failed", true);
      row.emplace("zoom", Json(std::move(zoom)));
    }
    selections.emplace_back(std::move(row));
  }
  state.emplace("subscriptions", Json(std::move(selections)));

  // Recording: live health while a take runs; the last take's final health after.
  const bool active = take_.busy() && take_.phase() != TakePhase::Incomplete && take_.epoch() > 0;
  const auto healths = take_.phase() == TakePhase::Recording ? session_.health()
      : operation_.valid() ? session_.progress() : lastTakeHealth_;
  Json::Object recording{{"active", active}, {"phase", take_.phaseName()}, {"busy", take_.busy()}};
  if (!take_.key().id.empty()) recording.emplace("takeId", take_.key().id);
  if (take_.stopAt()) recording.emplace("stopReason", take_.stopReason());
  const auto& operationIds = take_.phase() == TakePhase::Opening ? startIds_ : stopIds_;
  if (take_.busy() && !operationIds.empty() && !operationIds.back().empty())
    recording.emplace("operationId", operationIds.back());
  if (take_.phase() == TakePhase::Recording) {
    if (const auto& capacity = session_.capacity()) recording.merge(capacity->fields());
    recording.emplace("plannedMinutes", static_cast<double>(takePlan_.minutes));
  }
  if (active) {
    recording.emplace("startedUtc", startedUtc_);
    recording.emplace("elapsedMs", static_cast<double>(((take_.stopAt() ? take_.stopAt() : steadyNow100ns()) - take_.epoch()) / 10'000));
  }
  if (!lastTakeDir_.empty()) recording.emplace("sessionDir", lastTakeDir_);
  std::string warning = recordingWarning_;
  if (warning.empty()) warning = diskWarning_;
  if (take_.phase() == TakePhase::Opening || take_.phase() == TakePhase::Stopping) {
    const auto waiting = (steadyNow100ns() - transitionSince_) / 10'000;
    recording.emplace("transitionMs", static_cast<double>(waiting));
    if (warning.empty() && waiting >= 5000) {
      warning = take_.phase() == TakePhase::Opening ? "Still opening the take." : "Still closing the take.";
      for (const auto& h : healths)
        if (h.state == "opening" || h.state == "finalizing") warning += " Waiting for S" + std::to_string(h.slot) + ".";
    }
  }
  const bool permissionLost = active && rawMediaActive_ && !*rawMediaActive_;
  if (permissionLost && warning.empty()) {
    warning = "Zoom raw data is not active (the host has not allowed this node to record). ISOs hold black and silence until it is.";
  }
  Json::Array warningList;
  if (!warning.empty()) {
    recording.emplace("warning", warning);
    warningList.emplace_back(warning);
  }
  if (permissionLost && warning.rfind("Zoom raw data", 0) != 0)
    warningList.emplace_back("Zoom raw data is not active. Check host recording permission.");
  if (!diskWarning_.empty() && diskWarning_ != warning) warningList.emplace_back(diskWarning_);
  if (take_.phase() == TakePhase::Recording && !session_.volumeWarning().empty() &&
      session_.volumeWarning() != diskWarning_ && session_.volumeWarning() != warning)
    warningList.emplace_back(session_.volumeWarning());
  Json::Array streams;
  for (const auto& h : healths) {
    Json::Object row{
        {"index", h.index},
        {"slot", h.slot},
        {"name", h.displayName},
        {"participantId", static_cast<double>(h.participantId)},
        {"path", h.path},
        {"state", h.state},
        {"videoFrames", static_cast<double>(h.videoFrames)},
        {"videoLost", static_cast<double>(h.videoLost)},
        {"videoDropped", static_cast<double>(h.videoDropped)},
        {"heldRepeats", static_cast<double>(h.heldRepeats)},
        {"encoderBacklogPeak", static_cast<double>(h.encoderBacklogPeak)},
        {"writeQueueDepth", static_cast<double>(h.writeQueueDepth)},
        {"writeQueuePeak", static_cast<double>(h.writeQueuePeak)},
        {"cadenceRepeats", static_cast<double>(h.cadenceRepeats)},
        {"cadenceSkipped", static_cast<double>(h.cadenceSkipped)},
        {"audioSamples", static_cast<double>(h.audioSamples)},
        {"silenceSamples", static_cast<double>(h.silenceSamples)},
        {"audioLostPackets", static_cast<double>(h.audioLostPackets)},
    };
    if (!h.encoder.empty()) row.emplace("encoder", h.encoder);
    if (options_.config.hardwareEncode && h.encoder == "software")
      warningList.emplace_back("S" + std::to_string(h.slot) +
          " switched to software encoding. Monitor CPU and backlog. Rehearse this load before production.");
    if (h.lastWidth) {
      row.emplace("width", static_cast<double>(h.lastWidth));
      row.emplace("height", static_cast<double>(h.lastHeight));
    }
    if (h.msSinceVideo >= 0) row.emplace("msSinceVideo", static_cast<double>(h.msSinceVideo));
    if (h.msSinceAudio >= 0) row.emplace("msSinceAudio", static_cast<double>(h.msSinceAudio));
    if (h.bytes > 0) row.emplace("bytes", static_cast<double>(h.bytes));
    if (h.heartbeatAgeMs >= 0 && h.state == "recording")
      row.emplace("writerHeartbeatMs", static_cast<double>(h.heartbeatAgeMs));
    if (h.probeFailed) row.emplace("probeFailed", true);
    else if (h.observedBytes >= 0 && h.state == "recording") {
      row.emplace("observedBytes", static_cast<double>(h.observedBytes));
      row.emplace("msSinceGrowth", static_cast<double>(h.msSinceGrowth));
    }
    if (h.worstDrain100ns > 0) {
      auto ms = [](auto ticks) { return static_cast<double>(ticks) / 10'000; };
      Json::Object timings{
          {"read", ms(h.worstRead100ns)}, {"conform", ms(h.worstConform100ns)},
          {"videoWrite", ms(h.worstVideoWrite100ns)}, {"audioWrite", ms(h.worstAudioWrite100ns)},
          {"drain", ms(h.worstDrain100ns)}, {"gap", ms(h.worstGap100ns)}};
      if (h.finalize100ns > 0) timings.emplace("finalize", ms(h.finalize100ns));
      row.emplace("worstMs", Json(std::move(timings)));
    }
    std::string streamWarning = isoMediaWarning(h);
    if (h.state == "recording" && h.heartbeatAgeMs >= 5000)
      streamWarning = "Writer stalled. Check the recording drive. Other slots continue.";
    else if (h.probeFailed && streamWarning.empty()) streamWarning = "Cannot measure file growth.";
    else if (h.msSinceGrowth >= 15000 && streamWarning.empty())
      streamWarning = "File size unchanged for 15 seconds. Check storage and encoder progress.";
    if (streamWarning.empty() && active && h.state == "recording") {
      if (h.msSinceVideo < 0 && ((take_.stopAt() ? take_.stopAt() : steadyNow100ns()) - take_.epoch()) > 50'000'000)
        streamWarning = "No video received yet.";
      else if (h.msSinceVideo > 3000)
        streamWarning = "No video for " + std::to_string(h.msSinceVideo / 1000) + " s.";
    }
    if (!streamWarning.empty()) {
      row.emplace("warning", streamWarning);
      warningList.emplace_back("S" + std::to_string(h.slot) + " " + streamWarning);
    }
    streams.emplace_back(std::move(row));
  }
  recording.emplace("warnings", Json(std::move(warningList)));
  recording.emplace("streams", Json(std::move(streams)));
  state.emplace("recording", Json(std::move(recording)));
  return Json(std::move(state));
}

}  // namespace corevideo::edge

#include "sensor_recording.h"
#include "tf_storage.h"
#include "sensor_bag_recorder.h"
#include "h264_mp4_recorder.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <thread>

namespace robobaton_demo {
namespace {
namespace fs = std::filesystem;
uint64_t NowMs() noexcept { return SteadyClockNowNs() / 1000000ULL; }
uint64_t NewId() {
  uint64_t id = 0;
  if (getrandom(&id, sizeof(id), 0) != sizeof(id) || id == 0)
    throw std::runtime_error("recording identity unavailable");
  return id;
}
std::string Quote(const std::string& text) {
  std::string result = "\"";
  for (unsigned char c : text) {
    if (c == '"' || c == '\\') { result += '\\'; result += static_cast<char>(c); }
    else if (c < 32) { char code[7]; std::snprintf(code, sizeof(code), "\\u%04x", c); result += code; }
    else result += static_cast<char>(c);
  }
  return result + '"';
}
}

class SensorRecording::Impl {
 public:
  explicit Impl(const Options& input) : options(input) {
    worker = std::thread([this] { Run(); });
    try {
      if (options.web_enabled) card_worker = std::thread([this] { MonitorCard(); });
    } catch (...) {
      Shutdown(false, nullptr);
      throw;
    }
  }
  ~Impl() { Shutdown(false, nullptr); }
  Options options;
  mutable std::mutex state_mutex;
  std::condition_variable wake, card_wake;
  std::thread worker, card_worker;
  std::mutex card_io;
  bool closing = false, pending = false, ready = false, source_success = false;
  bool busy = false;
  RecordingCommand command;
  uint64_t id = NewId(), request_id = 0, started_ms = 0, ended_ms = 0;
  int reply = 200;
  std::string state = "idle", format, storage = "runtime", path, error, outcome;
  bool complete = false, cleanup = true;
  bool startup_mp4 = false;
  uint64_t bytes = 0, dropped = 0, free_bytes = 0;
  uint64_t dropped_frames = 0;
  tf_storage::Snapshot tf;
  uint64_t tf_checked_ms = 0, busy_sequence = 0;
  tf_storage::Descriptor pinned_card{-1};
  std::atomic<bool> saving{false};
  RealtimeMutex admission;
  SensorBagRecorder* bag = nullptr;
  H264Mp4Recorder* mp4 = nullptr;
  std::unique_ptr<SensorBagRecorder> owned_bag;
  std::unique_ptr<H264Mp4Recorder> owned_mp4;
  H264Mp4SourceHealth health;
  icm42670_sample_t last{};
  bool have_sample = false, admission_failed = false, adopted = false;
  bool stop_at_group = false, group_closed = false;
  uint64_t encoded_timestamp = 0;
  uint32_t encoded_mask = 0;
  std::condition_variable_any encoded_progress;
  icm42670_runtime_health_t final_health = ICM42670_RUNTIME_HEALTH_INIT;

  void PrepareRecording() {
    health = {};
    have_sample = false; admission_failed = false;
    stop_at_group = group_closed = false;
    encoded_timestamp = 0; encoded_mask = 0;
  }
  void Adopt(SensorBagRecorder* input_bag, H264Mp4Recorder* input_mp4, const std::string& input_path) {
    const uint64_t next_id = NewId();
    std::lock_guard<RealtimeMutex> gate(admission);
    PrepareRecording();
    bag = input_bag; mp4 = input_mp4; adopted = true;
    std::lock_guard<std::mutex> lock(state_mutex);
    id = next_id; path = input_path; format = mp4 ? "mp4" : "rosbag";
    startup_mp4 = input_mp4 != nullptr;
    state = "recording"; started_ms = NowMs(); saving.store(true);
  }
  void Submit(const RecordingCommand& input) {
    std::lock_guard<std::mutex> lock(state_mutex);
    request_id = input.request_id;
    reply = 400;
    if (!input.request_id || input.action < 1 || input.action > 3) return;
    if (closing || !ready) { reply = 503; return; }
    if (input.expected_session_id != id || busy || pending) { reply = 409; return; }
    if (input.action != 2 && (saving.load() || state == "recording" || state == "stopping" || !cleanup)) {
      reply = 409; return;
    }
    if (input.action == 3 || (input.action == 1 && input.storage == 1)) {
      if (!tf.Mounted() || NowMs() - tf_checked_ms > 1000 || !input.expected_diskseq ||
          tf.sequence != input.expected_diskseq || (input.action == 1 && tf.available < tf_storage::kMinimumFree)) {
        reply = 409; return;
      }
    }
    if (input.action == 3) {
      tf = {};
      tf.state = "ejecting"; tf.sequence = input.expected_diskseq;
    } else if (input.action == 1) {
      if ((input.format != 1 && input.format != 2) || input.storage > 1 ||
          input.frame_skip > 1 || input.drop_min_interval < 2 ||
          (input.frame_skip && input.drop_min_interval != 2) ||
          (input.format == 2 && (!Mp4Available() || input.frame_skip))) return;
      state = "starting";
      startup_mp4 = false;
      path.clear(); error.clear(); outcome.clear(); complete = false; cleanup = true;
      format = input.format == 1 ? "rosbag" : "mp4";
      storage = input.storage ? "tf" : "runtime";
      bytes = dropped = dropped_frames = free_bytes = 0;
      started_ms = ended_ms = 0;
    } else {
      // Startup MP4 requires final IMU producer health from application shutdown.
      if (state != "recording" || startup_mp4) { reply = 409; return; }
      state = "stopping";
    }
    reply = 202; busy = true; command = input; pending = true; wake.notify_one();
  }
  bool Mp4Available() const noexcept {
    return options.video_codec == VideoCodec::kH264 && options.camera_mask == 15 &&
           (options.web_enabled || options.rtsp_enabled || !options.record_mp4_directory.empty());
  }
  std::string Json() const {
    std::lock_guard<std::mutex> lock(state_mutex);
    const auto duration = started_ms ? (ended_ms ? ended_ms : NowMs()) - started_ms : 0;
    const tf_storage::Snapshot unavailable;
    const auto& card = tf.state == "ejecting" || NowMs() - tf_checked_ms <= 1000 ? tf : unavailable;
    std::ostringstream out;
    out << "{\"request_id\":\"" << request_id << "\",\"reply_code\":" << reply
        << ",\"tf\":{\"state\":" << Quote(card.state) << ",\"filesystem\":" << Quote(card.filesystem)
        << ",\"diskseq\":\"" << card.sequence << "\",\"total_bytes\":\"" << card.total
        << "\",\"used_bytes\":\"" << card.used << "\",\"free_bytes\":\"" << card.available << "\"}"
        << ",\"session_id\":\"" << id << "\",\"state\":" << Quote(state)
        << ",\"format\":" << Quote(format) << ",\"storage\":" << Quote(storage)
        << ",\"path\":" << Quote(path.substr(0, 2048)) << ",\"error\":" << Quote(error.substr(0, 768))
        << ",\"outcome\":" << Quote(outcome) << ",\"data_complete\":" << (complete ? "true" : "false")
        << ",\"cleanup_complete\":" << (cleanup ? "true" : "false")
        << ",\"elapsed_ms\":\"" << duration << "\",\"bytes_written\":\"" << bytes
        << "\",\"dropped_groups\":\"" << dropped << "\",\"dropped_frames\":\"" << dropped_frames << "\",\"free_bytes\":\"" << free_bytes
        << "\",\"can_start\":" << (ready && !closing && !busy && cleanup && state != "recording" ? "true" : "false")
        << ",\"mp4_available\":" << (Mp4Available() ? "true" : "false")
        << ",\"health_scope\":" << Quote(startup_mp4 ? "producer_session" :
                                           (format == "mp4" ? "callback_window" : "")) << '}';
    return out.str();
  }
  void Start(const RecordingCommand& input) {
    const auto next_id = NewId();
    const fs::path root = input.storage ? fs::path(tf_storage::kMount) / "recordings" : "/root/demo/save_data";
    // 从核对设备起直到封装结束一直持有目录，正常卸载不能在两次路径访问之间穿插。
    tf_storage::Descriptor card(input.storage ? open(tf_storage::kMount, O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW) : -1);
    if (input.storage) {
      if (card.fd < 0) throw std::runtime_error("TF card unavailable");
      const auto current = tf_storage::Inspect(card.fd);
      if (!current.Mounted() || current.sequence != input.expected_diskseq)
        throw std::runtime_error("TF card changed or unavailable");
    }
    if (fs::is_symlink(root)) throw std::runtime_error("recording root must not be a symlink");
    fs::create_directories(root);
    struct statvfs space{};
    if (statvfs(root.c_str(), &space) != 0) throw std::runtime_error("recording storage unavailable");
    if (input.storage) {
      struct stat parent{}, directory{};
      if (fstat(card.fd, &parent) || lstat(root.c_str(), &directory) || !S_ISDIR(directory.st_mode) ||
          parent.st_dev != directory.st_dev) throw std::runtime_error("TF recording directory mismatch");
    }
    if (space.f_bavail * static_cast<uint64_t>(space.f_frsize) < tf_storage::kMinimumFree)
      throw std::runtime_error("recording storage has less than 64 MiB free");
    const auto output = root / ("session-" + std::to_string(next_id) + (input.format == 1 ? ".bag" : ""));
    Options selected = options;
    selected.record_frame_skip = input.frame_skip;
    selected.record_drop_min_interval = input.drop_min_interval;
    selected.record_bag_path.clear(); selected.record_mp4_directory.clear();
    std::unique_ptr<SensorBagRecorder> next_bag;
    std::unique_ptr<H264Mp4Recorder> next_mp4;
    if (input.format == 1) {
      selected.record_bag_path = output.string();
      next_bag = std::make_unique<SensorBagRecorder>(); next_bag->Start(selected, output.string());
    } else {
      selected.record_mp4_directory = output.string();
      next_mp4 = std::make_unique<H264Mp4Recorder>(); next_mp4->Start(selected, output.string());
    }
    {
      std::lock_guard<RealtimeMutex> gate(admission);
      PrepareRecording();
      owned_bag = std::move(next_bag); owned_mp4 = std::move(next_mp4);
      bag = owned_bag.get(); mp4 = owned_mp4.get(); adopted = false;
      std::swap(pinned_card.fd, card.fd);
      saving.store(true, std::memory_order_release);
    }
    std::lock_guard<std::mutex> lock(state_mutex);
    busy_sequence = 0;
    id = next_id; path = output.string(); format = input.format == 1 ? "rosbag" : "mp4";
    storage = input.storage ? "tf" : "runtime"; state = "recording";
    error.clear(); outcome.clear(); complete = false; cleanup = true;
    bytes = dropped = dropped_frames = 0; started_ms = NowMs(); ended_ms = 0;
  }
  void ObserveImu(const OutputImuSample& mapped) noexcept {
    std::lock_guard<RealtimeMutex> gate(admission);
    if (!saving.load(std::memory_order_acquire)) return;
    const auto& sample = mapped.native;
    if (sample.struct_size != sizeof(sample) || !sample.session_generation ||
        !sample.evidence_id || !sample.sample_monotonic_ns || !mapped.realtime_ns ||
        (sample.timestamp_mode != ICM42670_TIMESTAMP_MODE_HOST &&
         sample.timestamp_mode != ICM42670_TIMESTAMP_MODE_TMST) ||
        (sample.timestamp_mode == ICM42670_TIMESTAMP_MODE_TMST && !sample.sample_raw_ns)) {
      ++health.invalid_samples; return;
    }
    if (have_sample) {
      if (sample.session_generation != last.session_generation ||
          sample.timestamp_mode != last.timestamp_mode) ++health.invalid_samples;
      if (sample.sample_sequence == last.sample_sequence) ++health.sequence_duplicates;
      else if (sample.sample_sequence < last.sample_sequence) ++health.sequence_regressions;
      else health.sequence_gaps += sample.sample_sequence - last.sample_sequence - 1;
      const bool raw = sample.timestamp_mode == ICM42670_TIMESTAMP_MODE_TMST;
      const auto now = raw ? sample.sample_raw_ns : sample.sample_monotonic_ns;
      const auto previous = raw ? last.sample_raw_ns : last.sample_monotonic_ns;
      if (now == previous) ++health.timestamp_duplicates;
      else if (now < previous) ++health.timestamp_regressions;
    }
    have_sample = true; ++health.samples; last = sample;
    try { if (bag) bag->ObserveImu(mapped); if (mp4) mp4->ObserveImu(mapped); }
    catch (...) { admission_failed = true; }
  }
  void Stop(bool success, bool low_space = false) noexcept {
    SensorBagRecorder* finished_bag;
    H264Mp4Recorder* finished_mp4;
    if (!saving.load(std::memory_order_acquire)) return;
    icm42670_runtime_health_t final;
    { std::lock_guard<std::mutex> lock(state_mutex); final = final_health; state = "stopping"; busy = true; }
    {
      std::unique_lock<RealtimeMutex> gate(admission);
      if (!saving.load()) return;
      if (mp4 && success) {
        // Prefer a complete common encoded group without stalling shutdown.
        stop_at_group = true;
        encoded_progress.wait_for(gate, std::chrono::milliseconds(250), [this] { return group_closed; });
      }
      saving.store(false, std::memory_order_release);
      finished_bag = bag; finished_mp4 = mp4;
      if (finished_mp4) {
        health.callback_window_valid = !adopted && have_sample;
        if (adopted) health.producer = final;
        finished_mp4->SetSourceHealth(health);
      }
      success = success && !admission_failed && have_sample && health.invalid_samples == 0 &&
          health.sequence_gaps == 0 && health.sequence_duplicates == 0 &&
          health.sequence_regressions == 0 && health.timestamp_duplicates == 0 &&
          health.timestamp_regressions == 0;
      bag = nullptr; mp4 = nullptr;
    }
    std::string result_path, result_error, result_outcome;
    bool data_complete = false, cleanup_complete = true;
    uint64_t final_bytes = 0, final_dropped = 0, final_frames = 0;
    if (finished_bag) {
      const auto result = finished_bag->Finish(success);
      const auto stats = finished_bag->SnapshotStats();
      final_bytes = stats.writer_stats.raw_write_bytes; final_dropped = stats.recorder_dropped_groups;
      result_path = result.published_path.empty() ? result.quarantine_path : result.published_path;
      result_error = result.error; result_outcome = SensorBagFinishOutcomeName(result.outcome);
      data_complete = result.data_complete; cleanup_complete = result.cleanup_complete;
    } else if (finished_mp4) {
      const auto result = finished_mp4->Finish(success);
      const auto stats = finished_mp4->SnapshotStats();
      final_bytes = stats.encoded_bytes_written; final_frames = stats.encoded_frames_dropped;
      result_path = result.published_path; result_error = result.error;
      result_outcome = H264Mp4FinishOutcomeName(result.outcome);
      data_complete = result.data_complete; cleanup_complete = result.cleanup_complete;
    }
    if (pinned_card.fd >= 0) { close(pinned_card.fd); pinned_card.fd = -1; }
    std::lock_guard<std::mutex> lock(state_mutex);
    bytes = final_bytes; dropped = final_dropped; dropped_frames = final_frames;
    if (low_space && result_error.empty()) result_error = "Low storage: recording stopped to reserve finalization space";
    if (!result_path.empty()) path = result_path;
    error = result_error; outcome = result_outcome; complete = data_complete; cleanup = cleanup_complete;
    state = complete ? "complete" : (result_outcome == "published_partial" ? "partial" : "failed");
    ended_ms = NowMs();
    std::fprintf(stdout, "SENSOR_RECORDING_RESULT session_id=%llu format=%s outcome=%s data_complete=%s cleanup_complete=%s\n",
                 static_cast<unsigned long long>(id), format.c_str(), outcome.c_str(), complete ? "yes" : "no", cleanup ? "yes" : "no");
  }
  void MonitorCard() {
    std::unique_lock<std::mutex> lock(state_mutex);
    while (!closing) {
      lock.unlock();
      RefreshCard();
      lock.lock();
      card_wake.wait_for(lock, std::chrono::milliseconds(400), [this] { return closing; });
    }
  }
  void RefreshCard() {
    // 与弹出互斥，防止旧查询覆盖弹出结果。检查期间不占用状态锁或采集锁。
    std::lock_guard<std::mutex> io(card_io);
    {
      std::lock_guard<std::mutex> lock(state_mutex);
      if (closing || tf.state == "ejecting" || state == "starting") return;
    }
    const auto now = NowMs();
    auto snapshot = tf_storage::Inspect();
    std::lock_guard<std::mutex> lock(state_mutex);
    if (closing || tf.state == "ejecting") return;
    if (snapshot.Mounted() && snapshot.sequence == busy_sequence) snapshot.state = "busy";
    tf = std::move(snapshot); tf_checked_ms = now;
  }
  void Eject(uint64_t sequence) {
    std::lock_guard<std::mutex> io(card_io);
    const auto result = tf_storage::Exchange("eject " + std::to_string(sequence), 3000);
    auto snapshot = tf_storage::Inspect();
    std::lock_guard<std::mutex> lock(state_mutex);
    busy_sequence = result == "busy" ? sequence : 0;
    if (snapshot.Mounted() && snapshot.sequence == busy_sequence) snapshot.state = "busy";
    tf = std::move(snapshot); tf_checked_ms = NowMs();
    busy = false;
  }
  void Refresh() {
    uint64_t written = 0, lost = 0, lost_frames = 0, pending_bytes = 0;
    bool failed = false;
    {
      std::lock_guard<RealtimeMutex> gate(admission);
      if (bag) { const auto stats = bag->SnapshotStats(); written = stats.writer_stats.raw_write_bytes;
        lost = stats.recorder_dropped_groups; failed = bag->HasFatalError() || bag->DropPolicyStopped(); }
      if (mp4) { const auto stats = mp4->SnapshotStats(); written = stats.encoded_bytes_written;
        pending_bytes = stats.encoded_queue_current_bytes + stats.encoded_inflight_bytes;
        lost_frames = stats.encoded_frames_dropped; failed = mp4->HasFatalError(); }
      failed = saving.load() && (failed || admission_failed);
    }
    std::string current_path;
    {
      std::lock_guard<std::mutex> lock(state_mutex);
      if (saving.load()) { bytes = written; dropped = lost; dropped_frames = lost_frames; }
      if (saving.load() || storage != "tf") current_path = path;
      else if (!tf.Mounted()) free_bytes = 0;
    }
    struct statvfs space{};
    bool low_space = false;
    if (!current_path.empty() && statvfs(fs::path(current_path).parent_path().c_str(), &space) == 0) {
      std::lock_guard<std::mutex> lock(state_mutex);
      free_bytes = space.f_bavail * static_cast<uint64_t>(space.f_frsize);
      low_space = saving.load() && !adopted && tf_storage::LowSpace(free_bytes, pending_bytes);
    }
    if (failed || low_space) {
      {
        std::lock_guard<std::mutex> lock(state_mutex);
        if (closing || !saving.load()) return;
        if (pending && !failed) return;
        // 已接受的停止命令与写入故障重叠时，以失败路径收尾，不再执行第二次停止。
        pending = false;
        busy = true; state = "stopping";
      }
      Stop(!failed, low_space && !failed);
      std::lock_guard<std::mutex> lock(state_mutex); busy = false;
    }
  }
  void Run() noexcept {
    for (;;) {
      RecordingCommand next;
      bool execute = false, quit = false;
      {
        std::unique_lock<std::mutex> lock(state_mutex);
        wake.wait_for(lock, std::chrono::milliseconds(100), [this] { return pending || closing; });
        quit = closing;
        if (!quit && pending) { next = command; pending = false; execute = true; }
      }
      if (quit) { Stop(source_success); return; }
      try {
        if (execute) {
          if (next.action == 1) Start(next);
          else if (next.action == 2) Stop(true);
          else { Eject(next.expected_diskseq); continue; }
        }
        Refresh();
      } catch (const std::exception& failure) {
        std::lock_guard<std::mutex> lock(state_mutex);
        state = "failed"; error = failure.what(); ended_ms = NowMs();
      } catch (...) {
        std::lock_guard<std::mutex> lock(state_mutex);
        state = "failed"; error = "recording lifecycle failure"; ended_ms = NowMs();
      }
      if (execute) { std::lock_guard<std::mutex> lock(state_mutex); busy = false; }
    }
  }
  void Shutdown(bool success, const icm42670_runtime_health_t* final) noexcept {
    {
      std::lock_guard<std::mutex> lock(state_mutex);
      closing = true; source_success = success;
      if (final) final_health = *final;
      wake.notify_one();
      card_wake.notify_one();
    }
    if (worker.joinable()) worker.join();
    if (card_worker.joinable()) card_worker.join();
  }
};

SensorRecording::SensorRecording(const Options& options) : impl_(std::make_unique<Impl>(options)) {}
SensorRecording::~SensorRecording() = default;
void SensorRecording::AdoptStartup(SensorBagRecorder* bag, H264Mp4Recorder* mp4, const std::string& path) { impl_->Adopt(bag, mp4, path); }
void SensorRecording::SetSourceReady() noexcept { std::lock_guard<std::mutex> lock(impl_->state_mutex); impl_->ready = true; }
void SensorRecording::Submit(const RecordingCommand& command) { impl_->Submit(command); }
std::string SensorRecording::StatusJson() const { return impl_->Json(); }
bool SensorRecording::Saving() const noexcept { return impl_->saving.load(std::memory_order_acquire); }
void SensorRecording::ObserveImu(const OutputImuSample& sample) noexcept { impl_->ObserveImu(sample); }
void SensorRecording::ObserveFrameSet(const sc132_frame_set_t& set) noexcept {
  std::lock_guard<RealtimeMutex> gate(impl_->admission);
  if (!impl_->saving.load()) return;
  try {
    if (impl_->bag) (void)impl_->bag->TryAcceptFrameSet(set);
    if (impl_->mp4) impl_->mp4->ObserveFrameSet(set);
  } catch (...) { impl_->admission_failed = true; }
}
void SensorRecording::ObserveEncoded(int id, const prrtsp_encoded_frame_v2& frame) noexcept {
  std::lock_guard<RealtimeMutex> gate(impl_->admission);
  if (!impl_->mp4 || impl_->group_closed || id < 0 || id >= kMaxChannels) return;
  impl_->mp4->ObserveEncodedFrame(id, frame, !impl_->adopted);
  if (frame.timestamp_ns != impl_->encoded_timestamp) {
    impl_->encoded_timestamp = frame.timestamp_ns; impl_->encoded_mask = 0;
  }
  impl_->encoded_mask |= 1U << static_cast<uint32_t>(id);
  if (impl_->stop_at_group && impl_->encoded_mask == 15) {
    impl_->group_closed = true; impl_->encoded_progress.notify_all();
  }
}
void SensorRecording::Shutdown(bool success, const icm42670_runtime_health_t* health) noexcept { impl_->Shutdown(success, health); }
void SensorRecording::EncodedObserver(int id, const prrtsp_encoded_frame_v2& frame, void* user) noexcept {
  if (user) static_cast<SensorRecording*>(user)->ObserveEncoded(id, frame);
}
}  // namespace robobaton_demo

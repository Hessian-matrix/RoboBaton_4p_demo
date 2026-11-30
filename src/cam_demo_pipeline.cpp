#include "cam_demo_pipeline.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <exception>
#include <iostream>
#include <limits>
#include <mutex>
#include <new>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <time.h>
#include <unistd.h>

#include "cam_demo_media.h"

namespace robobaton_demo {
namespace {

constexpr int32_t kErrorCallback = -1001;
constexpr int32_t kErrorWorker = -1003;
constexpr int32_t kErrorJoin = -1004;
constexpr int32_t kErrorSourceLiveness = -1005;

class FrameQueue {
 public:
  FrameQueue() = default;
  FrameQueue(const FrameQueue&) = delete;
  FrameQueue& operator=(const FrameQueue&) = delete;

  struct Snapshot {
    size_t size = 0U;
    uint64_t full_rejects = 0U;
  };

  struct Rejection {
    const char* kind = nullptr;
    Snapshot queue;
    bool observed = false;
  };

  bool Push(QueuedFrame&& frame, Rejection& rejection) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopped_) {
      rejection = {"closed", {frames_.size(), full_rejects_}, true};
      return false;
    }
    if (frames_.size() >= kQueueCapacity) {
      ++full_rejects_;
      rejection = {"full", {frames_.size(), full_rejects_}, true};
      return false;
    }
    try {
      frames_.emplace_back(std::move(frame));
    } catch (...) {
      rejection = {nullptr, {frames_.size(), full_rejects_}, true};
      throw;
    }
    condition_.notify_one();
    return true;
  }

  bool Pop(QueuedFrame* frame) {
    std::unique_lock<std::mutex> lock(mutex_);
    condition_.wait(lock, [&] { return stopped_ || !frames_.empty(); });
    if (frames_.empty()) {
      return false;
    }
    *frame = std::move(frames_.front());
    frames_.pop_front();
    return true;
  }

  Snapshot GetSnapshot() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return Snapshot{frames_.size(), full_rejects_};
  }

  void StopAndDrain() noexcept {
    std::deque<QueuedFrame> detached;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopped_ = true;
      // 锁内只 detach；可能进入 vendor 的 frame release 在 mutex 外执行。
      detached.swap(frames_);
    }
    condition_.notify_all();
    detached.clear();
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable condition_;
  std::deque<QueuedFrame> frames_;
  uint64_t full_rejects_ = 0U;
  bool stopped_ = false;
};

class GroupSendBarrier {
 public:
  void Configure(uint32_t mask) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    mask_ = mask;
    current_group_ = 0U;
    waiting_mask_ = 0U;
    arrived_mask_ = 0U;
    processed_mask_ = 0U;
    waiting_groups_.fill(0U);
    stopped_ = false;
  }

  bool Wait(int camera_id, uint64_t group_id) noexcept {
    std::unique_lock<std::mutex> lock(mutex_);
    const uint32_t bit = 1U << static_cast<uint32_t>(camera_id);
    waiting_groups_[camera_id] = group_id;
    waiting_mask_ |= bit;
    while (!stopped_) {
      if (current_group_ == 0U && waiting_mask_ == mask_) {
        uint64_t candidate = std::numeric_limits<uint64_t>::max();
        for (int id = 0; id < kMaxChannels; ++id) {
          if ((mask_ & (1U << static_cast<uint32_t>(id))) != 0U) {
            candidate = std::min(candidate, waiting_groups_[id]);
          }
        }
        current_group_ = candidate;
        condition_.notify_all();
      }
      if (group_id < current_group_) {
        waiting_mask_ &= ~bit;
        return false;
      }
      if (group_id == current_group_) {
        break;
      }
      condition_.wait(lock);
    }
    if (stopped_) {
      waiting_mask_ &= ~bit;
      return false;
    }

    waiting_mask_ &= ~bit;
    arrived_mask_ |= bit;
    if (arrived_mask_ == mask_) {
      condition_.notify_all();
    } else {
      condition_.wait(lock, [&] { return stopped_ || arrived_mask_ == mask_; });
    }
    return !stopped_;
  }

  void MarkProcessed(int camera_id, uint64_t group_id) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopped_ || group_id != current_group_) {
      return;
    }
    processed_mask_ |= 1U << static_cast<uint32_t>(camera_id);
    if (processed_mask_ == mask_) {
      current_group_ = 0U;
      arrived_mask_ = 0U;
      processed_mask_ = 0U;
      condition_.notify_all();
    }
  }

  void Stop() noexcept {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopped_ = true;
    }
    condition_.notify_all();
  }

 private:
  std::mutex mutex_;
  std::condition_variable condition_;
  std::array<uint64_t, kMaxChannels> waiting_groups_{};
  uint32_t mask_ = 0U;
  uint32_t waiting_mask_ = 0U;
  uint32_t arrived_mask_ = 0U;
  uint32_t processed_mask_ = 0U;
  uint64_t current_group_ = 0U;
  bool stopped_ = false;
};

struct FrameSetDiagnosticItem {
  uint32_t camera_id = 0U;
  uint64_t sequence = 0U;
  uint64_t frame_id = 0U;
  uint64_t timestamp_ns = 0U;
  TimestampDomain timestamp_domain = TimestampDomain::kUnknown;
};

struct FrameSetDiagnosticSnapshot {
  bool valid = false;
  uint32_t camera_count = 0U;
  uint64_t group_id = 0U;
  uint64_t group_timestamp_ns = 0U;
  TimestampDomain group_timestamp_domain = TimestampDomain::kUnknown;
  uint64_t group_max_skew_ns = 0U;
  uint64_t calculated_skew_ns = 0U;
  std::array<FrameSetDiagnosticItem, kMaxChannels> items{};
};

struct CallbackFailureContext {
  const char* stage = "frame_set_header";
  const char* kind = nullptr;
  uint32_t item_index = SC132_FRAME_SET_MAX_CAMERAS;
  int32_t source_status = SC132_STATUS_OK;
  FrameQueue::Rejection rejection;
};

struct CallbackFailureSnapshot {
  CallbackFailureContext context;
  const char* exception_kind = nullptr;
  uint64_t raw_ns = 0U;
  uint32_t struct_size = 0U;
  uint32_t camera_count = 0U;
  uint32_t source_generation = 0U;
  uint64_t group_id = 0U;
  uint64_t group_timestamp_ns = 0U;
  std::array<FrameSetDiagnosticItem, kMaxChannels> items{};
};

uint64_t CallbackFailureRawNs() noexcept {
  timespec now{};
  if (::clock_gettime(CLOCK_MONOTONIC_RAW, &now) != 0) {
    return 0U;
  }
  return static_cast<uint64_t>(now.tv_sec) * 1000000000ULL +
         static_cast<uint64_t>(now.tv_nsec);
}

struct ChannelDiagnosticValues {
  uint64_t interval_send_count = 0U;
  uint64_t interval_send_duration_ns = 0U;
  uint64_t interval_send_max_ns = 0U;
  uint64_t last_sequence = 0U;
  uint64_t last_group_id = 0U;
  uint64_t last_group_skew_ns = 0U;
  uint64_t last_camera_timestamp_ns = 0U;
  uint64_t last_rtsp_timestamp_ns = 0U;
  TimestampDomain last_camera_timestamp_domain = TimestampDomain::kUnknown;
  TimestampDomain last_rtsp_timestamp_domain = TimestampDomain::kUnknown;
  uint64_t last_pipeline_duration_ns = 0U;
};

struct SendDiagnosticSample {
  uint64_t sequence = 0U;
  uint64_t group_id = 0U;
  uint64_t group_max_skew_ns = 0U;
  uint64_t camera_timestamp_ns = 0U;
  uint64_t rtsp_timestamp_ns = 0U;
  TimestampDomain camera_timestamp_domain = TimestampDomain::kUnknown;
  TimestampDomain rtsp_timestamp_domain = TimestampDomain::kUnknown;
  uint64_t enqueue_timestamp_ns = 0U;
};

struct ChannelDiagnosticState {
  std::mutex mutex;
  ChannelDiagnosticValues values;
};

template <typename... Args>
bool AppendDiagnostic(std::array<char, 4096>* output, size_t* used,
                      const char* format, Args... args) noexcept {
  if (output == nullptr || used == nullptr || *used >= output->size()) {
    return false;
  }
  const int count = std::snprintf(output->data() + *used, output->size() - *used,
                                  format, args...);
  if (count < 0 || static_cast<size_t>(count) >= output->size() - *used) {
    return false;
  }
  *used += static_cast<size_t>(count);
  return true;
}

bool WriteDiagnostic(const char* data, size_t size) noexcept {
  while (size > 0U) {
    const ssize_t written = ::write(STDOUT_FILENO, data, size);
    if (written > 0) {
      data += written;
      size -= static_cast<size_t>(written);
      continue;
    }
    if (written < 0 && errno == EINTR) {
      continue;
    }
    return false;
  }
  return true;
}

uint64_t MsToNs(uint32_t milliseconds) noexcept {
  return static_cast<uint64_t>(milliseconds) * 1000000ULL;
}

uint32_t RuntimeMonitorIntervalMs(const Options& options) noexcept {
  const uint32_t diagnostic_ms =
      static_cast<uint32_t>(std::max(options.diagnostic_interval_ms, 1));
  if (options.source_liveness_timeout_ms == 0U) {
    return diagnostic_ms;
  }
  const uint32_t liveness_poll_ms =
      std::max<uint32_t>(20U,
                         std::min<uint32_t>(100U,
                                            options.source_liveness_timeout_ms / 10U));
  if (!options.diagnostics) {
    return liveness_poll_ms;
  }
  return std::min<uint32_t>(diagnostic_ms, liveness_poll_ms);
}

}  // namespace

class FramePipeline::Impl {
 public:
  Impl(Options options, MediaChannels* media, PipelineHooks hooks)
      : options_(std::move(options)), media_(media), hooks_(hooks),
        encoding_required_(EncodingRequired(options_)),
        non_rtsp_encoded_consumers_(options_.web_enabled ||
                                   !options_.record_mp4_directory.empty() ||
                                   (options_.capture_enabled &&
                                    !options_.capture_directory.empty())) {
    if (media_ == nullptr) {
      throw std::invalid_argument("FramePipeline requires media owner");
    }
    group_barrier_.Configure(options_.camera_mask);
  }

  ~Impl() = default;

  void StartWorkers() {
    try {
      for (int camera_id = 0; camera_id < kMaxChannels; ++camera_id) {
        if (!CameraMaskContains(options_.camera_mask, camera_id)) {
          continue;
        }
        std::function<void()> entry = [this, camera_id] { WorkerEntry(camera_id); };
        if (hooks_.create_thread != nullptr) {
          workers_[camera_id] = hooks_.create_thread(std::move(entry), hooks_.user);
        } else {
          workers_[camera_id] = std::thread(std::move(entry));
        }
        worker_owned_[camera_id].store(true, std::memory_order_release);
      }
    } catch (...) {
      // worker 创建失败只停止 consumer，不发布空闲态 SC stop 请求。
      RecordFailure(kErrorWorker);
      BeginShutdown(false);
      throw;
    }
  }

  void StartRuntimeMonitor() {
    if (!options_.diagnostics && options_.source_liveness_timeout_ms == 0U) {
      return;
    }
    try {
      monitor_worker_ = std::thread(&Impl::RuntimeMonitorEntry, this);
      monitor_owned_.store(true, std::memory_order_release);
    } catch (...) {
      // monitor 创建失败只停止 consumer，不发布空闲态 SC stop 请求。
      RecordFailure(kErrorWorker);
      BeginShutdown(false);
      throw;
    }
  }

  sc132_frame_set_config_t MakeFrameSetConfig(FramePipeline* owner) const {
    sc132_frame_set_config_t config = SC132_FRAME_SET_CONFIG_INIT;
    config.callback = FramePipeline::FrameSetCallback;
    config.user_data = owner;
    config.camera_count = static_cast<uint32_t>(CameraMaskPopCount(options_.camera_mask));
    config.width = static_cast<uint32_t>(OutputWidth(options_));
    config.height = static_cast<uint32_t>(OutputHeight(options_));
    config.timeout_ms = options_.frame_set_timeout_ms;
    config.max_skew_ns = options_.frame_set_max_skew_ns;
    return config;
  }

  void MarkSourceStarted() noexcept {
    last_source_progress_ns_.store(SteadyClockNowNs(), std::memory_order_release);
    source_started_.store(true, std::memory_order_release);
  }

  void HandleFrameSet(const sc132_frame_set_t& frame_set, CallbackFailureContext& failure) {
    if (!accepting_.load(std::memory_order_acquire)) {
      return;
    }
    const uint32_t expected_count =
        static_cast<uint32_t>(CameraMaskPopCount(options_.camera_mask));
    if (frame_set.struct_size != sizeof(frame_set) || frame_set.camera_count == 0U ||
        frame_set.camera_count != expected_count ||
        frame_set.camera_count > SC132_FRAME_SET_MAX_CAMERAS) {
      failure.kind = frame_set.struct_size == sizeof(frame_set) && frame_set.camera_count == 0U
                         ? "empty" : "invalid";
      throw std::runtime_error("invalid SC frame-set header");
    }

    sc132_frame_set_t mapped_frame_set = frame_set;
    const TimestampDomain sc132_timestamp_domain = Sc132OutputTimestampDomain(options_);
    const uint64_t output_group_timestamp_ns =
        frame_set.group_timestamp_ns;
    mapped_frame_set.group_timestamp_ns = output_group_timestamp_ns;
    uint32_t observed_mask = 0U;
    std::array<QueuedFrame, kMaxChannels> jobs{};
    for (uint32_t index = 0; index < frame_set.camera_count; ++index) {
      const sc132_frame_set_item_t& item = frame_set.items[index];
      if (item.camera_id >= static_cast<uint32_t>(kMaxChannels) || item.frame == nullptr ||
          !CameraMaskContains(options_.camera_mask, static_cast<int>(item.camera_id))) {
        failure.stage = "frame_set_item";
        failure.kind = "invalid";
        failure.item_index = index;
        throw std::runtime_error("invalid SC frame-set item");
      }
      const uint32_t bit = 1U << item.camera_id;
      if ((observed_mask & bit) != 0U) {
        failure.stage = "frame_set_item";
        failure.kind = "duplicate_camera";
        failure.item_index = index;
        throw std::runtime_error("duplicate SC camera id");
      }
      observed_mask |= bit;

      sc132_frame_info_t info{};
      info.struct_size = sizeof(info);
      const int32_t info_status = sc132_frame_get_info(item.frame, &info);
      if (info_status != SC132_STATUS_OK ||
          info.struct_size != sizeof(info) || info.camera_id != item.camera_id ||
          info.sequence != item.sequence || info.frame_id != item.frame_id ||
          info.timestamp_ns != item.timestamp_ns || info.width != item.width ||
          info.height != item.height || info.y_data == nullptr || info.uv_data == nullptr) {
        failure.stage = "frame_get_info";
        failure.item_index = index;
        failure.kind = info_status == SC132_STATUS_OK ? "mismatch" : "source_status";
        failure.source_status = info_status;
        throw std::runtime_error("SC frame info mismatch");
      }
      const uint64_t output_camera_timestamp_ns = info.timestamp_ns;
      mapped_frame_set.items[index].timestamp_ns = output_camera_timestamp_ns;
      const int32_t retain_status = sc132_frame_retain(item.frame);
      if (retain_status != SC132_STATUS_OK) {
        failure.stage = "frame_retain";
        failure.item_index = index;
        failure.kind = "source_status";
        failure.source_status = retain_status;
        throw std::runtime_error("SC frame retain failed");
      }

      // retain 后立即转交 move-only RAII job，异常由栈展开 release。
      QueuedFrame& job = jobs[index];
      job.frame = item.frame;
      job.channel = static_cast<int>(item.camera_id);
      job.sequence = info.sequence;
      job.frame_id = info.frame_id;
      job.raw_frame_id = info.raw_frame_id;
      job.exposure = info.exposure;
      job.group_id = frame_set.group_id;
      job.group_timestamp_ns = output_group_timestamp_ns;
      job.group_max_skew_ns = frame_set.max_skew_ns;
      job.camera_timestamp_ns = output_camera_timestamp_ns;
      job.rtsp_timestamp_ns = output_group_timestamp_ns;
      job.group_timestamp_domain = sc132_timestamp_domain;
      job.camera_timestamp_domain = sc132_timestamp_domain;
      job.rtsp_timestamp_domain = sc132_timestamp_domain;
      failure.stage = "enqueue_clock";
      failure.item_index = index;
      job.enqueue_timestamp_ns = PipelineNowNs();
      job.y_data = info.y_data;
      job.uv_data = info.uv_data;
      job.y_phys = info.y_phys;
      job.uv_phys = info.uv_phys;
      job.y_size = info.y_size;
      job.uv_size = info.uv_size;
      job.width = info.width;
      job.height = info.height;
      job.stride = info.stride;
      job.vstride = info.vstride;
    }
    if (observed_mask != options_.camera_mask) {
      failure.stage = "frame_set_mask";
      failure.item_index = SC132_FRAME_SET_MAX_CAMERAS;
      failure.kind = "mismatch";
      throw std::runtime_error("SC frame-set mask mismatch");
    }

    CaptureFrameSetDiagnostics(mapped_frame_set);
    RecordSourceProgress();
    if (hooks_.on_frame_set != nullptr) {
      failure.stage = "frame_set_hook";
      failure.item_index = SC132_FRAME_SET_MAX_CAMERAS;
      hooks_.on_frame_set(mapped_frame_set, hooks_.user);
    }
    for (uint32_t index = 0; index < frame_set.camera_count; ++index) {
      failure.item_index = index;
      if (hooks_.before_queue_insert != nullptr) {
        failure.stage = "before_queue_insert";
        hooks_.before_queue_insert(hooks_.user);
      }
      const int camera_id = jobs[index].channel;
      failure.stage = "queue_insert";
      if (!queues_[camera_id].Push(std::move(jobs[index]), failure.rejection)) {
        failure.kind = failure.rejection.kind;
        throw std::runtime_error("SC frame queue closed or full");
      }
    }
  }

  bool TrySetFirstError(int32_t error) noexcept {
    int32_t expected = 0;
    return first_error_.compare_exchange_strong(expected, error, std::memory_order_acq_rel);
  }

  void RecordFailure(int32_t error) noexcept {
    TrySetFirstError(error == 0 ? kErrorWorker : error);
    g_stop_requested.store(true, std::memory_order_release);
  }

  void RequestFailure(int32_t error) noexcept {
    RecordFailure(error);
    BeginShutdown(true);
  }

  void RequestCallbackFailure(const sc132_frame_set_t& frame_set,
                              const CallbackFailureContext& failure,
                              const char* exception_kind) noexcept {
    if (TrySetFirstError(kErrorCallback)) {
      auto& snapshot = callback_failure_;
      snapshot.context = failure;
      snapshot.exception_kind = exception_kind;
      snapshot.raw_ns = CallbackFailureRawNs();
      snapshot.struct_size = frame_set.struct_size;
      if (frame_set.struct_size == sizeof(frame_set)) {
        snapshot.camera_count = frame_set.camera_count;
        snapshot.source_generation = frame_set.reserved[SC132_GROUP_GENERATION];
        snapshot.group_id = frame_set.group_id;
        snapshot.group_timestamp_ns = frame_set.group_timestamp_ns;
        if (frame_set.camera_count <= snapshot.items.size()) {
          for (uint32_t index = 0; index < frame_set.camera_count; ++index) {
            const auto& item = frame_set.items[index];
            snapshot.items[index] = {item.camera_id, item.sequence, item.frame_id,
                                     item.timestamp_ns};
          }
        }
      }
      // Publish after copying scalars: callback-owned source metadata is not
      // valid by the time the shutdown owner reads this record.
      callback_failure_pending_.store(true, std::memory_order_release);
    }
    g_stop_requested.store(true, std::memory_order_release);
    // 异常不得跨越 C ABI；callback 不执行日志 I/O 或 blocking cleanup。
    BeginShutdown(true);
  }

  void ReportCallbackFailure() noexcept {
    // Early cleanup failures may race the publisher; never wait for a snapshot.
    if (!callback_failure_pending_.exchange(false, std::memory_order_acquire)) {
      return;
    }
    const auto& snapshot = callback_failure_;
    const auto& failure = snapshot.context;
    std::array<char, 4096> line;
    size_t used = 0U;
    if (!AppendDiagnostic(&line, &used,
                          "fatal: frame_set_callback first_error=%d stage=%s kind=%s "
                          "exception=%s pid=%ld raw_ns=%llu struct_size=%u expected_mask=0x%x",
                          kErrorCallback, failure.stage,
                          failure.kind != nullptr ? failure.kind : snapshot.exception_kind,
                          snapshot.exception_kind, static_cast<long>(getpid()),
                          static_cast<unsigned long long>(snapshot.raw_ns),
                          snapshot.struct_size, options_.camera_mask)) {
      return;
    }
    if (snapshot.struct_size == sizeof(sc132_frame_set_t) &&
        !AppendDiagnostic(&line, &used,
                          " source_generation=%u group_id=%llu group_ts_ns=%llu "
                          "group_ts_domain=%s camera_count=%u",
                          snapshot.source_generation,
                          static_cast<unsigned long long>(snapshot.group_id),
                          static_cast<unsigned long long>(snapshot.group_timestamp_ns),
                          TimestampDomainName(Sc132OutputTimestampDomain(options_)),
                          snapshot.camera_count)) {
      return;
    }
    if (failure.item_index < snapshot.items.size() &&
        !AppendDiagnostic(&line, &used, " item_index=%u", failure.item_index)) {
      return;
    }
    if (failure.source_status != SC132_STATUS_OK &&
        !AppendDiagnostic(&line, &used, " source_status=%d", failure.source_status)) {
      return;
    }
    if (failure.rejection.observed &&
        !AppendDiagnostic(&line, &used, " queue=%zu/%zu queue_full_rejects=%llu",
                          failure.rejection.queue.size, kQueueCapacity,
                          static_cast<unsigned long long>(failure.rejection.queue.full_rejects))) {
      return;
    }
    if (snapshot.camera_count <= snapshot.items.size()) {
      for (uint32_t index = 0; index < snapshot.camera_count; ++index) {
        const auto& item = snapshot.items[index];
        if (!AppendDiagnostic(&line, &used, " cam%u(seq=%llu,frame_id=%llu,camera_ts_ns=%llu)",
                              item.camera_id, static_cast<unsigned long long>(item.sequence),
                              static_cast<unsigned long long>(item.frame_id),
                              static_cast<unsigned long long>(item.timestamp_ns))) {
          return;
        }
      }
    }
    if (AppendDiagnostic(&line, &used, "%s", "\n")) {
      (void)std::fwrite(line.data(), 1U, used, stderr);
      (void)std::fflush(stderr);
    }
  }

  void BeginShutdown(bool request_sc_stop) noexcept {
    accepting_.store(false, std::memory_order_release);
    if (request_sc_stop &&
        !sc_stop_requested_.exchange(true, std::memory_order_acq_rel)) {
      // 非阻塞 request_stop 可由 producer callback/consumer worker 调用；blocking stop
      // 明确留给 FinishSc132Shutdown 所在 lifecycle owner。
      sc132_request_stop();
    }
    if (!shutdown_started_.exchange(true, std::memory_order_acq_rel)) {
      group_barrier_.Stop();
      for (FrameQueue& queue : queues_) {
        queue.StopAndDrain();
      }
      diagnostics_condition_.notify_all();
    }
  }

  bool Join() noexcept {
    bool success = true;
    for (int camera_id = 0; camera_id < kMaxChannels; ++camera_id) {
      if (!worker_owned_[camera_id].load(std::memory_order_acquire)) {
        continue;
      }
      bool joined = false;
      try {
        if (hooks_.join_thread != nullptr) {
          joined = hooks_.join_thread(workers_[camera_id], hooks_.user);
        } else {
          workers_[camera_id].join();
          joined = true;
        }
      } catch (const std::system_error&) {
        joined = false;
      } catch (...) {
        joined = false;
      }
      if (joined) {
        worker_owned_[camera_id].store(false, std::memory_order_release);
      } else {
        success = false;
      }
    }

    if (monitor_owned_.load(std::memory_order_acquire)) {
      bool joined = false;
      try {
        if (hooks_.join_thread != nullptr) {
          joined = hooks_.join_thread(monitor_worker_, hooks_.user);
        } else {
          monitor_worker_.join();
          joined = true;
        }
      } catch (...) {
        joined = false;
      }
      if (joined) {
        monitor_owned_.store(false, std::memory_order_release);
      } else {
        success = false;
      }
    }

    if (!success) {
      int32_t expected = 0;
      first_error_.compare_exchange_strong(expected, kErrorJoin, std::memory_order_acq_rel);
      quiescent_.store(false, std::memory_order_release);
      return false;
    }
    quiescent_.store(true, std::memory_order_release);
    return true;
  }

  bool HasJoinableThread() const noexcept {
    for (const std::thread& worker : workers_) {
      if (worker.joinable()) {
        return true;
      }
    }
    return monitor_worker_.joinable();
  }

  int32_t FirstError() const noexcept { return first_error_.load(std::memory_order_acquire); }

  uint64_t TotalSentFrames(int camera_id) const noexcept {
    if (camera_id < 0 || camera_id >= kMaxChannels) {
      return 0U;
    }
    return total_sent_[camera_id].load(std::memory_order_acquire);
  }

  uint64_t TotalProgressFrames(int camera_id) const noexcept {
    if (camera_id < 0 || camera_id >= kMaxChannels) return 0U;
    return encoding_required_ ? TotalSentFrames(camera_id)
                              : total_raw_processed_[camera_id].load(std::memory_order_acquire);
  }

  bool IsQuiescent() const noexcept { return quiescent_.load(std::memory_order_acquire); }

  bool RtspPreviewComplete() const noexcept {
    for (int camera_id = 0; camera_id < kMaxChannels; ++camera_id) {
      if (CameraMaskContains(options_.camera_mask, camera_id) &&
          rtsp_preview_degraded_[camera_id].load(std::memory_order_acquire)) {
        return false;
      }
    }
    return true;
  }

  uint64_t RtspPreviewDroppedFrames(int camera_id) const noexcept {
    if (camera_id < 0 || camera_id >= kMaxChannels) {
      return 0U;
    }
    return rtsp_preview_dropped_[camera_id].load(std::memory_order_acquire);
  }

  int32_t RtspPreviewLastError(int camera_id) const noexcept {
    if (camera_id < 0 || camera_id >= kMaxChannels) {
      return PRRTSP_E_INVALID_ARGUMENT;
    }
    return rtsp_preview_last_error_[camera_id].load(std::memory_order_acquire);
  }

#ifdef RELEASE008_TESTING
  size_t OwnedThreadCountForTesting() const noexcept {
    size_t count = 0U;
    for (int camera_id = 0; camera_id < kMaxChannels; ++camera_id) {
      if (worker_owned_[camera_id].load(std::memory_order_acquire) ||
          workers_[camera_id].joinable()) {
        ++count;
      }
    }
    if (monitor_owned_.load(std::memory_order_acquire) || monitor_worker_.joinable()) {
      ++count;
    }
    return count;
  }
#endif

 private:


  bool HasNonRtspEncodedConsumers() const noexcept {
    return non_rtsp_encoded_consumers_;
  }

  bool ShouldDegradeRtspPreview(int32_t result) const noexcept {
    if (!options_.rtsp_enabled ||
        options_.rtsp_preview_failure_policy != RtspPreviewFailurePolicy::kDegradePreview) {
      return false;
    }
    // 其他 AU 消费者仍依赖 codec；只有明确的 RTSP 错误可隔离该 sink。
    if (HasNonRtspEncodedConsumers()) {
      return result == PRRTSP_E_RTSP;
    }
    return result == PRRTSP_E_TIMEOUT || result == PRRTSP_E_RTSP ||
           result == PRRTSP_E_CODEC || result == PRRTSP_E_STATE ||
           result == PRRTSP_E_CLEANUP_REQUIRED;
  }

  void RecordRtspPreviewDrop(int camera_id, int32_t result) noexcept {
    rtsp_preview_last_error_[camera_id].store(result, std::memory_order_release);
    rtsp_preview_dropped_[camera_id].fetch_add(1U, std::memory_order_acq_rel);
    if (!rtsp_preview_degraded_[camera_id].exchange(true, std::memory_order_acq_rel)) {
      std::fprintf(stderr, "warning: RTSP preview degraded camera=%d status=%d\n", camera_id,
                   result);
      (void)std::fflush(stderr);
    }
  }
  uint64_t PipelineNowNs() const { return SteadyClockNowNs(); }

  void RecordSourceProgress() noexcept {
    source_frame_sets_seen_.fetch_add(1U, std::memory_order_acq_rel);
    last_source_progress_ns_.store(SteadyClockNowNs(), std::memory_order_release);
  }

  uint64_t SourceStaleMs(uint64_t now_ns) const noexcept {
    if (!source_started_.load(std::memory_order_acquire)) {
      return 0U;
    }
    const uint64_t last_ns = last_source_progress_ns_.load(std::memory_order_acquire);
    if (last_ns == 0U || now_ns <= last_ns) {
      return 0U;
    }
    return (now_ns - last_ns) / 1000000ULL;
  }

  bool CheckSourceLiveness(uint64_t now_ns) noexcept {
    if (options_.source_liveness_timeout_ms == 0U ||
        !source_started_.load(std::memory_order_acquire) ||
        shutdown_started_.load(std::memory_order_acquire) ||
        first_error_.load(std::memory_order_acquire) != 0) {
      return true;
    }
    const uint64_t last_ns = last_source_progress_ns_.load(std::memory_order_acquire);
    if (last_ns == 0U || now_ns < last_ns ||
        now_ns - last_ns < MsToNs(options_.source_liveness_timeout_ms)) {
      return true;
    }
    const uint64_t stale_ms = (now_ns - last_ns) / 1000000ULL;
    if (!source_liveness_reported_.exchange(true, std::memory_order_acq_rel)) {
      std::fprintf(stderr,
                   "fatal: liveness stage=source_matcher source_frame_sets_seen=%llu "
                   "stale_ms=%llu timeout_ms=%u\n",
                   static_cast<unsigned long long>(
                       source_frame_sets_seen_.load(std::memory_order_acquire)),
                   static_cast<unsigned long long>(stale_ms),
                   options_.source_liveness_timeout_ms);
      (void)std::fflush(stderr);
    }
    RequestFailure(kErrorSourceLiveness);
    return false;
  }

  void CaptureFrameSetDiagnostics(const sc132_frame_set_t& frame_set) noexcept {
    FrameSetDiagnosticSnapshot snapshot;
    snapshot.valid = true;
    snapshot.camera_count = frame_set.camera_count;
    snapshot.group_id = frame_set.group_id;
    snapshot.group_timestamp_ns = frame_set.group_timestamp_ns;
    snapshot.group_timestamp_domain = Sc132OutputTimestampDomain(options_);
    snapshot.group_max_skew_ns = frame_set.max_skew_ns;

    uint64_t oldest_timestamp_ns = std::numeric_limits<uint64_t>::max();
    uint64_t newest_timestamp_ns = 0U;
    for (uint32_t index = 0U; index < frame_set.camera_count; ++index) {
      const sc132_frame_set_item_t& item = frame_set.items[index];
      snapshot.items[index] = FrameSetDiagnosticItem{item.camera_id, item.sequence,
                                                     item.frame_id, item.timestamp_ns,
                                                     snapshot.group_timestamp_domain};
      oldest_timestamp_ns = std::min(oldest_timestamp_ns, item.timestamp_ns);
      newest_timestamp_ns = std::max(newest_timestamp_ns, item.timestamp_ns);
    }
    snapshot.calculated_skew_ns = newest_timestamp_ns - oldest_timestamp_ns;

    std::lock_guard<std::mutex> lock(frame_set_diagnostics_mutex_);
    frame_set_diagnostics_ = snapshot;
  }

  void RecordSuccessfulSend(int camera_id, const SendDiagnosticSample& sample,
                            uint64_t send_duration_ns,
                            uint64_t pipeline_duration_ns) noexcept {
    // 发送线程和诊断线程共用该锁，保证次数、耗时和末帧字段来自同一提交边界。
    ChannelDiagnosticState& state = channel_diagnostics_[camera_id];
    std::lock_guard<std::mutex> lock(state.mutex);
    ChannelDiagnosticValues& values = state.values;
    values.last_sequence = sample.sequence;
    values.last_group_id = sample.group_id;
    values.last_group_skew_ns = sample.group_max_skew_ns;
    values.last_camera_timestamp_ns = sample.camera_timestamp_ns;
    values.last_rtsp_timestamp_ns = sample.rtsp_timestamp_ns;
    values.last_camera_timestamp_domain = sample.camera_timestamp_domain;
    values.last_rtsp_timestamp_domain = sample.rtsp_timestamp_domain;
    values.last_pipeline_duration_ns = pipeline_duration_ns;
    ++values.interval_send_count;
    values.interval_send_duration_ns += send_duration_ns;
    if (send_duration_ns > values.interval_send_max_ns) {
      values.interval_send_max_ns = send_duration_ns;
    }
    total_sent_[camera_id].fetch_add(1U, std::memory_order_relaxed);
  }

  bool EmitDiagnostics(double elapsed_seconds) noexcept {
    std::array<char, 4096> output{};
    size_t used = 0U;
    FrameSetDiagnosticSnapshot frame_set_snapshot;
    const uint64_t diagnostic_now_ns = SteadyClockNowNs();
    {
      std::lock_guard<std::mutex> lock(frame_set_diagnostics_mutex_);
      frame_set_snapshot = frame_set_diagnostics_;
    }

    if (frame_set_snapshot.valid) {
      if (!AppendDiagnostic(&output, &used,
                            "frameset group_id=%llu group_ts_ns=%llu "
                            "group_ts_domain=%s group_skew_ns=%llu calc_skew_ns=%llu",
                            static_cast<unsigned long long>(frame_set_snapshot.group_id),
                            static_cast<unsigned long long>(
                                frame_set_snapshot.group_timestamp_ns),
                            TimestampDomainName(frame_set_snapshot.group_timestamp_domain),
                            static_cast<unsigned long long>(
                                frame_set_snapshot.group_max_skew_ns),
                            static_cast<unsigned long long>(
                                frame_set_snapshot.calculated_skew_ns))) {
        return false;
      }
      for (uint32_t index = 0U; index < frame_set_snapshot.camera_count; ++index) {
        const FrameSetDiagnosticItem& item = frame_set_snapshot.items[index];
        if (!AppendDiagnostic(&output, &used,
                              " cam%u(seq=%llu,frame_id=%llu,camera_ts_ns=%llu,"
                              "camera_ts_domain=%s)",
                              item.camera_id,
                              static_cast<unsigned long long>(item.sequence),
                              static_cast<unsigned long long>(item.frame_id),
                              static_cast<unsigned long long>(item.timestamp_ns),
                              TimestampDomainName(item.timestamp_domain))) {
          return false;
        }
      }
      if (!AppendDiagnostic(&output, &used, "%s", "\n")) {
        return false;
      }
    }
    if (source_started_.load(std::memory_order_acquire) ||
        source_frame_sets_seen_.load(std::memory_order_acquire) > 0U) {
      if (!AppendDiagnostic(
              &output, &used,
              "source frame_sets_seen=%llu stale_ms=%llu liveness_timeout_ms=%u\n",
              static_cast<unsigned long long>(
                  source_frame_sets_seen_.load(std::memory_order_acquire)),
              static_cast<unsigned long long>(SourceStaleMs(diagnostic_now_ns)),
              options_.source_liveness_timeout_ms)) {
        return false;
      }
    }

    for (int camera_id = 0; camera_id < kMaxChannels; ++camera_id) {
      if (!CameraMaskContains(options_.camera_mask, camera_id)) {
        continue;
      }
      ChannelDiagnosticValues diagnostic;
      uint64_t total_sent = 0U;
      const uint64_t preview_dropped =
          rtsp_preview_dropped_[camera_id].load(std::memory_order_acquire);
      const bool preview_degraded =
          rtsp_preview_degraded_[camera_id].load(std::memory_order_acquire);
      const int32_t preview_last_error =
          rtsp_preview_last_error_[camera_id].load(std::memory_order_acquire);
      // 锁内复制并清零区间字段，避免一次发送被拆分到两个统计周期。
      {
        ChannelDiagnosticState& state = channel_diagnostics_[camera_id];
        std::lock_guard<std::mutex> lock(state.mutex);
        diagnostic = state.values;
        state.values.interval_send_count = 0U;
        state.values.interval_send_duration_ns = 0U;
        state.values.interval_send_max_ns = 0U;
        total_sent = total_sent_[camera_id].load(std::memory_order_relaxed);
      }
      if (total_sent == 0U && preview_dropped == 0U) {
        continue;
      }

      const FrameQueue::Snapshot queue = queues_[camera_id].GetSnapshot();
      const double fps = elapsed_seconds > 0.0
                             ? static_cast<double>(diagnostic.interval_send_count) /
                                   elapsed_seconds
                             : 0.0;
      const double send_average_ms =
          diagnostic.interval_send_count > 0U
              ? static_cast<double>(diagnostic.interval_send_duration_ns) /
                    static_cast<double>(diagnostic.interval_send_count) / 1000000.0
              : 0.0;
      const double send_max_ms =
          static_cast<double>(diagnostic.interval_send_max_ns) / 1000000.0;
      const uint64_t pipeline_delay_ms =
          diagnostic.last_pipeline_duration_ns / 1000000U;

      if (!AppendDiagnostic(
              &output, &used,
              "cam%d fps=%.2f last_seq=%llu group_id=%llu group_skew_ns=%llu "
              "queue=%zu/%zu queue_full_rejects=%llu pipeline_delay_ms=%llu "
              "camera_ts_ns=%llu camera_ts_domain=%s rtsp_ts_ns=%llu "
              "rtsp_ts_domain=%s send_avg_ms=%.2f send_max_ms=%.2f "
              "rtsp_endpoint=ch%d rtsp_port=%d rtsp_enabled=%d rtsp_degraded=%d "
              "rtsp_preview_dropped=%llu rtsp_last_error=%d "
              "encoding_generation=%llu monotonic_ns=%llu sent_total=%llu\n",
              camera_id, fps,
              static_cast<unsigned long long>(diagnostic.last_sequence),
              static_cast<unsigned long long>(diagnostic.last_group_id),
              static_cast<unsigned long long>(diagnostic.last_group_skew_ns),
              queue.size, kQueueCapacity,
              static_cast<unsigned long long>(queue.full_rejects),
              static_cast<unsigned long long>(pipeline_delay_ms),
              static_cast<unsigned long long>(diagnostic.last_camera_timestamp_ns),
              TimestampDomainName(diagnostic.last_camera_timestamp_domain),
              static_cast<unsigned long long>(diagnostic.last_rtsp_timestamp_ns),
              TimestampDomainName(diagnostic.last_rtsp_timestamp_domain),
              send_average_ms, send_max_ms, camera_id + 1,
              options_.rtsp_enabled && !preview_degraded
                  ? RtspPortForChannel(options_, camera_id) : 0,
              options_.rtsp_enabled && !preview_degraded ? 1 : 0,
              preview_degraded ? 1 : 0,
              static_cast<unsigned long long>(preview_dropped), preview_last_error,
              static_cast<unsigned long long>(media_->StreamGeneration(camera_id)),
              static_cast<unsigned long long>(diagnostic_now_ns),
              static_cast<unsigned long long>(total_sent))) {
        return false;
      }
    }
    return used == 0U || WriteDiagnostic(output.data(), used);
  }

  void WorkerEntry(int camera_id) noexcept {
    try {
      while (true) {
        QueuedFrame frame;
        if (!queues_[camera_id].Pop(&frame)) {
          break;
        }
        if (hooks_.on_queued_frame != nullptr) {
          hooks_.on_queued_frame(frame, hooks_.user);
        }
        if (!group_barrier_.Wait(camera_id, frame.group_id)) {
          break;
        }
        if (!encoding_required_) {
          group_barrier_.MarkProcessed(camera_id, frame.group_id);
          total_raw_processed_[camera_id].fetch_add(1U, std::memory_order_release);
          continue;
        }
        if (rtsp_preview_degraded_[camera_id].load(std::memory_order_acquire) &&
            !HasNonRtspEncodedConsumers()) {
          RecordRtspPreviewDrop(camera_id, RtspPreviewLastError(camera_id));
          group_barrier_.MarkProcessed(camera_id, frame.group_id);
          continue;
        }
        const SendDiagnosticSample sample{frame.sequence,
                                          frame.group_id,
                                          frame.group_max_skew_ns,
                                          frame.camera_timestamp_ns,
                                          frame.rtsp_timestamp_ns,
                                          frame.camera_timestamp_domain,
                                          frame.rtsp_timestamp_domain,
                                          frame.enqueue_timestamp_ns};
        const uint64_t send_start_ns = PipelineNowNs();
        const int32_t send_result = media_->Send(camera_id, frame);
        const uint64_t send_complete_ns = PipelineNowNs();
        if (send_result != PRRTSP_OK) {
          if (!rtsp_preview_degraded_[camera_id].load(std::memory_order_acquire) &&
              ShouldDegradeRtspPreview(send_result)) {
            RecordRtspPreviewDrop(camera_id, send_result);
            if (HasNonRtspEncodedConsumers()) {
              // send 已消费源租约且已回调本帧 AU；关闭成功后才允许新 encoder 接管。
              const int32_t reopen_result = media_->DisableRtsp(camera_id, options_);
              if (reopen_result != PRRTSP_OK) {
                RequestFailure(reopen_result);
                break;
              }
            }
            group_barrier_.MarkProcessed(camera_id, sample.group_id);
            continue;
          }
          // 保留原始 send status，失败帧 release 且不计成功。
          RequestFailure(send_result);
          break;
        }
        if (rtsp_preview_degraded_[camera_id].load(std::memory_order_acquire)) {
          RecordRtspPreviewDrop(camera_id, RtspPreviewLastError(camera_id));
        }
        group_barrier_.MarkProcessed(camera_id, sample.group_id);
        RecordSuccessfulSend(camera_id, sample, send_complete_ns - send_start_ns,
                             send_complete_ns - sample.enqueue_timestamp_ns);
      }
    } catch (...) {
      RequestFailure(kErrorWorker);
    }
  }

  void RuntimeMonitorEntry() noexcept {
    try {
      const uint32_t diagnostic_interval_ms =
          static_cast<uint32_t>(std::max(options_.diagnostic_interval_ms, 1));
      const uint32_t monitor_interval_ms = RuntimeMonitorIntervalMs(options_);
      uint64_t previous_report_ns = SteadyClockNowNs();
      uint64_t next_report_ns = previous_report_ns + MsToNs(diagnostic_interval_ms);
      std::unique_lock<std::mutex> lock(diagnostics_mutex_);
      while (!shutdown_started_.load(std::memory_order_acquire)) {
        const bool stopping = diagnostics_condition_.wait_for(
            lock, std::chrono::milliseconds(monitor_interval_ms),
            [&] { return shutdown_started_.load(std::memory_order_acquire); });
        if (stopping) {
          break;
        }
        const uint64_t now_ns = SteadyClockNowNs();
        if (!CheckSourceLiveness(now_ns)) {
          break;
        }
        if (!options_.diagnostics || now_ns < next_report_ns) {
          continue;
        }
        const double elapsed_seconds = now_ns > previous_report_ns
                                           ? static_cast<double>(now_ns - previous_report_ns) /
                                                 1000000000.0
                                           : 0.0;
        previous_report_ns = now_ns;
        next_report_ns = now_ns + MsToNs(diagnostic_interval_ms);
        lock.unlock();
        if (!EmitDiagnostics(elapsed_seconds)) {
          return;
        }
        lock.lock();
      }
    } catch (...) {
      RequestFailure(kErrorWorker);
    }
  }

  Options options_;
  MediaChannels* media_;
  PipelineHooks hooks_;
  const bool encoding_required_;
  const bool non_rtsp_encoded_consumers_;
  std::array<FrameQueue, kMaxChannels> queues_;
  GroupSendBarrier group_barrier_;
  std::array<std::thread, kMaxChannels> workers_;
  std::thread monitor_worker_;
  std::array<std::atomic<bool>, kMaxChannels> worker_owned_{};
  std::atomic<bool> monitor_owned_{false};
  std::array<std::atomic<uint64_t>, kMaxChannels> total_sent_{};
  std::array<std::atomic<uint64_t>, kMaxChannels> total_raw_processed_{};
  std::array<std::atomic<bool>, kMaxChannels> rtsp_preview_degraded_{};
  std::array<std::atomic<uint64_t>, kMaxChannels> rtsp_preview_dropped_{};
  std::array<std::atomic<int32_t>, kMaxChannels> rtsp_preview_last_error_{};
  std::array<ChannelDiagnosticState, kMaxChannels> channel_diagnostics_;
  std::mutex frame_set_diagnostics_mutex_;
  FrameSetDiagnosticSnapshot frame_set_diagnostics_;
  std::atomic<bool> accepting_{true};
  std::atomic<bool> shutdown_started_{false};
  std::atomic<bool> sc_stop_requested_{false};
  std::atomic<bool> quiescent_{false};
  std::atomic<int32_t> first_error_{0};
  CallbackFailureSnapshot callback_failure_;
  std::atomic<bool> callback_failure_pending_{false};
  std::atomic<bool> source_started_{false};
  std::atomic<uint64_t> last_source_progress_ns_{0U};
  std::atomic<uint64_t> source_frame_sets_seen_{0U};
  std::atomic<bool> source_liveness_reported_{false};
  std::mutex diagnostics_mutex_;
  std::condition_variable diagnostics_condition_;
};

FramePipeline::FramePipeline(Options options, MediaChannels* media, PipelineHooks hooks)
    : impl_(new Impl(std::move(options), media, hooks)) {}

FramePipeline::~FramePipeline() {
  impl_->BeginShutdown(false);
  (void)impl_->Join();
  // 真正 join failure 时 std::thread ownership 仍在，普通析构返回会隐式 terminate；
  // 显式终止更清楚，也防止上层误以为可以 close/restart producer。
  if (impl_->HasJoinableThread()) {
    std::terminate();
  }
}

void FramePipeline::StartWorkers() { impl_->StartWorkers(); }
void FramePipeline::StartRuntimeMonitor() { impl_->StartRuntimeMonitor(); }
void FramePipeline::MarkSourceStarted() noexcept { impl_->MarkSourceStarted(); }
sc132_frame_set_config_t FramePipeline::MakeFrameSetConfig() {
  return impl_->MakeFrameSetConfig(this);
}
void FramePipeline::BeginShutdown(bool request_sc_stop) noexcept {
  impl_->BeginShutdown(request_sc_stop);
}
bool FramePipeline::Join() noexcept { return impl_->Join(); }
int32_t FramePipeline::FirstError() const noexcept { return impl_->FirstError(); }
bool FramePipeline::HasFatalError() const { return impl_->FirstError() != 0; }
uint64_t FramePipeline::TotalSentFrames(int camera_id) const noexcept {
  return impl_->TotalSentFrames(camera_id);
}
uint64_t FramePipeline::TotalProgressFrames(int camera_id) const noexcept {
  return impl_->TotalProgressFrames(camera_id);
}
bool FramePipeline::IsQuiescent() const noexcept { return impl_->IsQuiescent(); }
bool FramePipeline::RtspPreviewComplete() const noexcept { return impl_->RtspPreviewComplete(); }
uint64_t FramePipeline::RtspPreviewDroppedFrames(int camera_id) const noexcept {
  return impl_->RtspPreviewDroppedFrames(camera_id);
}
int32_t FramePipeline::RtspPreviewLastError(int camera_id) const noexcept {
  return impl_->RtspPreviewLastError(camera_id);
}
#ifdef RELEASE008_TESTING
size_t FramePipeline::OwnedThreadCountForTesting() const noexcept {
  return impl_->OwnedThreadCountForTesting();
}
#endif

void FramePipeline::FrameSetCallback(const sc132_frame_set_t* frame_set, void* user) noexcept {
  if (frame_set == nullptr || user == nullptr) {
    return;
  }
  auto& impl = *static_cast<FramePipeline*>(user)->impl_;
  CallbackFailureContext failure;
  try {
    impl.HandleFrameSet(*frame_set, failure);
  } catch (const std::bad_alloc&) {
    impl.RequestCallbackFailure(*frame_set, failure, "bad_alloc");
  } catch (const std::exception&) {
    impl.RequestCallbackFailure(*frame_set, failure, "std_exception");
  } catch (...) {
    impl.RequestCallbackFailure(*frame_set, failure, "unknown_exception");
  }
}

Sc132ShutdownResult FinishSc132ShutdownDetailed(
    FramePipeline* pipeline, MediaChannels* rtsp,
    Sc132BeforeBlockingStopHook before_blocking_stop,
    void* before_blocking_stop_user) noexcept {
  Sc132ShutdownResult result;
  if (pipeline == nullptr || rtsp == nullptr) {
    return result;
  }
  pipeline->BeginShutdown(true);
  result.consumer_join_ok = pipeline->Join();
  if (!result.consumer_join_ok) {
    std::cerr << "fatal: consumer join failed; preserving producer ownership\n";
    pipeline->impl_->ReportCallbackFailure();
    return result;
  }
  result.ownership_quiescent = pipeline->IsQuiescent();
  result.rtsp_status_ok = rtsp->CaptureStatuses();
  // RTSP close 先归还 encoder 持有的最后一帧，再允许 SC132 等待 retained frame 归零。
  result.rtsp_close_ok = rtsp->CloseReverse();
  if (!result.rtsp_close_ok) {
    std::cerr << "fatal: RTSP close failed; preserving SC132 producer ownership\n";
    pipeline->impl_->ReportCallbackFailure();
    return result;
  }
  if (before_blocking_stop != nullptr) {
    before_blocking_stop(result, before_blocking_stop_user);
  }
  // 首次执行常规 cleanup；若底层 join 瞬时失败并保留 STOPPING，第二次按公共合同重试。
  // 已完成时 sc132_stop 按 generation 状态幂等返回，不重复 teardown。
  sc132_stop();
  sc132_stop();
  result.sc132_cleanup_reached = true;
  // The SC132 cleanup path waits for admitted callbacks; consumer join alone does not.
  pipeline->impl_->ReportCallbackFailure();
  return result;
}

bool FinishSc132Shutdown(FramePipeline* pipeline, MediaChannels* rtsp) noexcept {
  const Sc132ShutdownResult result = FinishSc132ShutdownDetailed(pipeline, rtsp);
  return result.consumer_join_ok && result.rtsp_status_ok && result.rtsp_close_ok &&
         result.sc132_cleanup_reached && result.ownership_quiescent;
}

}  // namespace robobaton_demo

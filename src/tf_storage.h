#pragma once

#include <cstdint>
#include <fcntl.h>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <unistd.h>

namespace robobaton_demo::tf_storage {

constexpr char kMount[] = "/mnt/sdcard";
constexpr uint64_t kMinimumFree = 64ULL * 1024 * 1024;

// 基础余量用于分片、管道缓冲、索引与刷盘；另计尚未交给封装器的编码数据。
inline bool LowSpace(uint64_t available, uint64_t pending_bytes) {
  return available < kMinimumFree || available - kMinimumFree < pending_bytes;
}

struct Descriptor {
  explicit Descriptor(int value) : fd(value) {}
  Descriptor(const Descriptor&) = delete;
  Descriptor& operator=(const Descriptor&) = delete;
  ~Descriptor() { if (fd >= 0) close(fd); }
  int fd;
};

struct Snapshot {
  std::string state = "unavailable";
  std::string filesystem;
  uint64_t sequence = 0, total = 0, used = 0, available = 0;
  bool Mounted() const { return state == "ready" || state == "busy"; }
};

// 由状态监测或录制管理线程调用；服务离线或检查超时不能卡住采集回调。
inline std::string Exchange(const std::string& command, int timeout_ms) {
  Descriptor channel(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
  const sockaddr_un endpoint{AF_UNIX, "/run/4p-tf/control"};
  if (channel.fd < 0 || connect(channel.fd, reinterpret_cast<const sockaddr*>(&endpoint), sizeof(endpoint)) ||
      send(channel.fd, command.data(), command.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(command.size()))
    return "unavailable";
  pollfd pending{channel.fd, POLLIN, 0};
  if (poll(&pending, 1, timeout_ms) == 0) return "checking";
  char data[128];
  const auto n = recv(channel.fd, data, sizeof(data), MSG_TRUNC);
  return n > 0 && n < static_cast<ssize_t>(sizeof(data)) ? std::string(data, n) : "error";
}

inline Snapshot Inspect(int pinned = -1) {
  const auto reply = Exchange("inspect", 80);
  Snapshot info;
  if (reply == "absent" || reply == "checking" || reply == "read_only" || reply == "unavailable") {
    info.state = reply;
    return info;
  }
  info.state = "error";
  std::istringstream fields(reply);
  std::string state, kind;
  uint64_t sequence = 0, device = 0;
  if (!(fields >> state >> sequence) || !sequence) return info;
  if (state == "ejected" && fields.eof()) {
    info.state = state;
    info.sequence = sequence;
    return info;
  }
  if (state != "ready" || !(fields >> kind >> device) || !fields.eof() ||
      (kind != "exfat" && kind != "vfat" && kind != "ext4")) return info;
  // 在应用自己的挂载空间核实设备，不能把挂载点下层的系统盘容量当成卡容量。
  Descriptor local(pinned < 0 ? open(kMount, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1);
  const int fd = pinned < 0 ? local.fd : pinned;
  struct stat node{};
  struct statvfs space{};
  if (fd < 0 || fstat(fd, &node) || node.st_dev != device || fstatvfs(fd, &space) ||
      !space.f_frsize || !space.f_blocks || space.f_bavail > space.f_bfree || space.f_bfree > space.f_blocks)
    return info;
  if (space.f_flag & ST_RDONLY) {
    info.state = "read_only";
    return info;
  }
  info.state = state;
  info.filesystem = kind;
  info.sequence = sequence;
  info.total = space.f_blocks * static_cast<uint64_t>(space.f_frsize);
  info.used = (space.f_blocks - space.f_bfree) * static_cast<uint64_t>(space.f_frsize);
  info.available = space.f_bavail * static_cast<uint64_t>(space.f_frsize);
  return info;
}

}  // namespace robobaton_demo::tf_storage

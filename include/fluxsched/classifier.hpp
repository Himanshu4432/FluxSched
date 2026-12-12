#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace fluxsched {

struct DetectedWorker {
  uint32_t pid = 0;
  std::string comm;
  std::string reason; // e.g., "open /dev/nvidia0" or "comm match"
};

// Identifies inference server / GPU-feeder processes by inspecting Linux /proc/<pid>/fd
// for open NVIDIA/DRM GPU device descriptors and matching known inference worker names.
class WorkerClassifier {
 public:
  static bool matches_comm_pattern(const std::string& comm);
  static bool is_gpu_device_path(const std::string& target_path);
  static std::vector<DetectedWorker> scan_procfs();
};

} // namespace fluxsched

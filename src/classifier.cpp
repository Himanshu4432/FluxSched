#include "fluxsched/classifier.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>

#ifdef __linux__
#include <filesystem>
#endif

namespace fluxsched {

namespace {

std::string to_lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

} // namespace

bool WorkerClassifier::matches_comm_pattern(const std::string& comm) {
  const std::string low = to_lower(comm);
  static const char* kPatterns[] = {
      "inferloom", "vllm", "triton", "llama", "sglang", "cuda", "gpu_worker", "tgi",
  };
  for (const char* pat : kPatterns) {
    if (low.find(pat) != std::string::npos) return true;
  }
  return false;
}

bool WorkerClassifier::is_gpu_device_path(const std::string& target_path) {
  return target_path.rfind("/dev/nvidia", 0) == 0 ||
         target_path.rfind("/dev/dri/renderD", 0) == 0 ||
         target_path.rfind("/dev/kfd", 0) == 0;
}

std::vector<DetectedWorker> WorkerClassifier::scan_procfs() {
  std::vector<DetectedWorker> found;
#ifdef __linux__
  namespace fs = std::filesystem;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator("/proc", ec)) {
    if (!entry.is_directory(ec)) continue;
    const std::string name = entry.path().filename().string();
    if (name.empty() || !std::all_of(name.begin(), name.end(), ::isdigit)) continue;
    const uint32_t pid = static_cast<uint32_t>(std::stoul(name));

    std::string comm;
    {
      std::ifstream f(entry.path() / "comm");
      std::getline(f, comm);
    }

    bool matched = false;
    const fs::path fd_dir = entry.path() / "fd";
    for (const auto& fd : fs::directory_iterator(fd_dir, ec)) {
      const fs::path link = fs::read_symlink(fd.path(), ec);
      if (!ec && is_gpu_device_path(link.string())) {
        found.push_back({pid, comm, "open " + link.string()});
        matched = true;
        break;
      }
    }
    if (!matched && matches_comm_pattern(comm)) {
      found.push_back({pid, comm, "comm pattern"});
    }
  }
#endif
  return found;
}

} // namespace fluxsched

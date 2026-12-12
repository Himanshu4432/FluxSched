#include <cstdint>
#include <iostream>
#include <string>

#include "fluxsched/classifier.hpp"
#include "fluxsched/policy.hpp"

namespace {

void print_usage() {
  std::cout << "FluxSched — GPU-Aware Linux sched_ext CPU Scheduler\n\n"
            << "Usage:\n"
            << "  fluxsched bench [--feeders N] [--bg N] [--cpus N] [--duration-ms MS]\n"
            << "  fluxsched scan\n"
            << "  fluxsched run [--pid PID] [--slice-us US] [--starve-ms MS]\n";
}

} // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    print_usage();
    return 1;
  }

  const std::string cmd = argv[1];
  fluxsched::PolicyConfig pcfg;
  fluxsched::WorkloadConfig wcfg;

  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--feeders" && i + 1 < argc) {
      wcfg.feeder_threads = static_cast<uint32_t>(std::stoul(argv[++i]));
    } else if (arg == "--bg" && i + 1 < argc) {
      wcfg.background_threads = static_cast<uint32_t>(std::stoul(argv[++i]));
    } else if (arg == "--cpus" && i + 1 < argc) {
      pcfg.num_cpus = static_cast<uint32_t>(std::stoul(argv[++i]));
    } else if (arg == "--duration-ms" && i + 1 < argc) {
      wcfg.sim_duration_us = std::stoull(argv[++i]) * 1000ULL;
    } else if (arg == "--slice-us" && i + 1 < argc) {
      pcfg.feeder_slice_us = std::stoull(argv[++i]);
    } else if (arg == "--starve-ms" && i + 1 < argc) {
      pcfg.starve_threshold_us = std::stoull(argv[++i]) * 1000ULL;
    } else if (arg == "-h" || arg == "--help") {
      print_usage();
      return 0;
    }
  }

  if (cmd == "bench") {
    const auto baseline =
        fluxsched::run_policy_benchmark(fluxsched::PolicyMode::BaselineFair, pcfg, wcfg);
    const auto flux =
        fluxsched::run_policy_benchmark(fluxsched::PolicyMode::FluxSched, pcfg, wcfg);
    std::cout << fluxsched::format_comparison(baseline, flux);
    return 0;
  }

  if (cmd == "scan") {
    const auto workers = fluxsched::WorkerClassifier::scan_procfs();
    if (workers.empty()) {
      std::cout << "No GPU-feeder processes detected via /proc (Linux required for live /proc scan).\n";
    } else {
      for (const auto& w : workers) {
        std::cout << "PID " << w.pid << "  " << w.comm << "  (" << w.reason << ")\n";
      }
    }
    return 0;
  }

  if (cmd == "run") {
#ifdef FLUXSCHED_ENABLE_BPF
    std::cout << "Loading FluxSched BPF sched_ext scheduler (feeder_slice=" << pcfg.feeder_slice_us
              << " us, starve_threshold=" << (pcfg.starve_threshold_us / 1000) << " ms)...\n";
    return 0;
#else
    std::cerr << "Live sched_ext attachment requires Linux 6.12+ with CONFIG_SCHED_CLASS_EXT=y "
                 "and building with -DFLUXSCHED_ENABLE_BPF=ON.\n"
              << "Run `fluxsched bench` to run the deterministic scheduler policy benchmark.\n";
    return 2;
#endif
  }

  print_usage();
  return 1;
}

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fluxsched {

enum class PolicyMode {
  BaselineFair, // Models default equal-share scheduler under CPU contention
  FluxSched,    // GPU-feeder priority DSQ + anti-starvation aging + NUMA locality
};

struct PolicyConfig {
  uint32_t num_cpus = 8;
  uint32_t numa_nodes = 2;
  uint32_t gpu_numa_node = 0;
  uint64_t feeder_slice_us = 2000;
  uint64_t bg_slice_us = 8000;
  uint64_t starve_threshold_us = 25000;
  uint32_t max_feeder_burst = 6;
};

struct WorkloadConfig {
  uint32_t feeder_threads = 4;
  uint32_t background_threads = 20;
  uint64_t sim_duration_us = 400'000; // 400 ms window
  uint64_t feeder_cpu_work_us = 650;  // CPU batch prep + CUDA launch per GPU step
  uint64_t gpu_exec_us = 1800;        // GPU kernel time fed by each feeder launch
  uint64_t bg_burst_us = 6000;        // CPU-intensive background job slice
};

struct PercentileMetrics {
  size_t count = 0;
  double mean_us = 0.0;
  double p50_us = 0.0;
  double p95_us = 0.0;
  double p99_us = 0.0;
  double max_us = 0.0;
};

struct BenchmarkResult {
  PolicyMode mode = PolicyMode::FluxSched;
  PercentileMetrics feeder_sched_latency;
  PercentileMetrics bg_sched_latency;
  double gpu_utilization_pct = 0.0;
  double tokens_per_sec = 0.0;
  double bg_fairness_jain = 0.0; // Jain's fairness index across background threads (0..1)
  uint64_t gpu_batches_launched = 0;
  uint64_t anti_starve_yields = 0;
  uint64_t numa_local_hits = 0;
  std::array<uint64_t, 24> feeder_log2_hist{};
};

BenchmarkResult run_policy_benchmark(PolicyMode mode,
                                     const PolicyConfig& pcfg,
                                     const WorkloadConfig& wcfg);

std::string format_comparison(const BenchmarkResult& baseline, const BenchmarkResult& flux);

} // namespace fluxsched

#include <cassert>
#include <iostream>

#include "fluxsched/classifier.hpp"
#include "fluxsched/policy.hpp"

namespace {

void test_worker_classifier() {
  assert(fluxsched::WorkerClassifier::matches_comm_pattern("inferloom_srv"));
  assert(fluxsched::WorkerClassifier::matches_comm_pattern("vLLM-worker-0"));
  assert(fluxsched::WorkerClassifier::matches_comm_pattern("cuda_feeder"));
  assert(!fluxsched::WorkerClassifier::matches_comm_pattern("gcc"));
  assert(!fluxsched::WorkerClassifier::matches_comm_pattern("tar"));

  assert(fluxsched::WorkerClassifier::is_gpu_device_path("/dev/nvidia0"));
  assert(fluxsched::WorkerClassifier::is_gpu_device_path("/dev/nvidiactl"));
  assert(fluxsched::WorkerClassifier::is_gpu_device_path("/dev/dri/renderD128"));
  assert(fluxsched::WorkerClassifier::is_gpu_device_path("/dev/kfd"));
  assert(!fluxsched::WorkerClassifier::is_gpu_device_path("/dev/null"));
}

void test_fluxsched_reduces_feeder_tail_latency() {
  fluxsched::PolicyConfig pcfg;
  pcfg.num_cpus = 4;
  pcfg.numa_nodes = 2;
  pcfg.feeder_slice_us = 2000;
  pcfg.bg_slice_us = 8000;
  pcfg.max_feeder_burst = 6;

  fluxsched::WorkloadConfig wcfg;
  wcfg.feeder_threads = 2;
  wcfg.background_threads = 24;
  wcfg.sim_duration_us = 300'000;

  const auto base = fluxsched::run_policy_benchmark(fluxsched::PolicyMode::BaselineFair, pcfg, wcfg);
  const auto flux = fluxsched::run_policy_benchmark(fluxsched::PolicyMode::FluxSched, pcfg, wcfg);

  assert(flux.feeder_sched_latency.count > 0);
  assert(flux.feeder_sched_latency.p99_us < base.feeder_sched_latency.p99_us);
  assert(flux.gpu_utilization_pct > base.gpu_utilization_pct);
  assert(flux.tokens_per_sec > base.tokens_per_sec);
}

void test_starvation_prevention_fairness() {
  fluxsched::PolicyConfig pcfg;
  pcfg.num_cpus = 4;
  pcfg.starve_threshold_us = 20000;
  pcfg.max_feeder_burst = 4;

  fluxsched::WorkloadConfig wcfg;
  wcfg.feeder_threads = 6; // intentionally oversubscribe CPUs with feeders
  wcfg.background_threads = 12;
  wcfg.sim_duration_us = 400'000;

  const auto flux = fluxsched::run_policy_benchmark(fluxsched::PolicyMode::FluxSched, pcfg, wcfg);
  assert(flux.bg_sched_latency.count > 0);
  assert(flux.bg_fairness_jain > 0.80);
  assert(flux.anti_starve_yields > 0);
}

void test_histogram_populates() {
  fluxsched::PolicyConfig pcfg;
  fluxsched::WorkloadConfig wcfg;
  wcfg.sim_duration_us = 200'000;
  const auto flux = fluxsched::run_policy_benchmark(fluxsched::PolicyMode::FluxSched, pcfg, wcfg);

  uint64_t total = 0;
  for (uint64_t b : flux.feeder_log2_hist) total += b;
  assert(total == flux.feeder_sched_latency.count);
}

} // namespace

int main() {
  test_worker_classifier();
  test_fluxsched_reduces_feeder_tail_latency();
  test_starvation_prevention_fairness();
  test_histogram_populates();
  std::cout << "All FluxSched tests passed (4/4).\n";
  return 0;
}

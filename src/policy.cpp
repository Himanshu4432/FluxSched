#include "fluxsched/policy.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <iomanip>
#include <numeric>
#include <queue>
#include <sstream>

namespace fluxsched {

namespace {

struct SimTask {
  uint32_t id = 0;
  bool is_feeder = false;
  uint32_t preferred_node = 0;
  uint64_t enqueued_us = 0;
  uint64_t remaining_us = 0;
  uint64_t total_cpu_us = 0;
  uint64_t vtime_us = 0;
};

uint32_t log2_bucket(uint64_t us) {
  uint32_t r = 0;
  while (us > 1 && r < 23) {
    us >>= 1;
    ++r;
  }
  return r;
}

PercentileMetrics summarize(std::vector<uint64_t> samples) {
  PercentileMetrics m;
  m.count = samples.size();
  if (samples.empty()) return m;
  std::sort(samples.begin(), samples.end());
  const double sum = std::accumulate(samples.begin(), samples.end(), 0.0);
  m.mean_us = sum / static_cast<double>(samples.size());

  auto pct = [&](double p) {
    if (samples.size() == 1) return static_cast<double>(samples[0]);
    const double idx = p * static_cast<double>(samples.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(idx));
    const size_t hi = static_cast<size_t>(std::ceil(idx));
    return static_cast<double>(samples[lo]) * (1.0 - (idx - lo)) +
           static_cast<double>(samples[hi]) * (idx - lo);
  };
  m.p50_us = pct(0.50);
  m.p95_us = pct(0.95);
  m.p99_us = pct(0.99);
  m.max_us = static_cast<double>(samples.back());
  return m;
}

double jains_fairness(const std::vector<uint64_t>& values) {
  if (values.empty()) return 1.0;
  double sum = 0.0;
  double sum_sq = 0.0;
  for (uint64_t v : values) {
    const double dv = static_cast<double>(v);
    sum += dv;
    sum_sq += dv * dv;
  }
  if (sum_sq == 0.0) return 1.0;
  return (sum * sum) / (static_cast<double>(values.size()) * sum_sq);
}

struct WakeEvent {
  uint64_t time_us;
  uint32_t task_idx;
  bool operator>(const WakeEvent& o) const { return time_us > o.time_us; }
};

} // namespace

BenchmarkResult run_policy_benchmark(PolicyMode mode,
                                     const PolicyConfig& pcfg,
                                     const WorkloadConfig& wcfg) {
  BenchmarkResult res;
  res.mode = mode;

  const uint32_t cpus = std::max(1U, pcfg.num_cpus);
  const uint32_t cpus_per_node = std::max(1U, cpus / std::max(1U, pcfg.numa_nodes));

  std::vector<SimTask> tasks;
  tasks.reserve(wcfg.feeder_threads + wcfg.background_threads);

  for (uint32_t i = 0; i < wcfg.feeder_threads; ++i) {
    tasks.push_back({i, true, pcfg.gpu_numa_node, 0, wcfg.feeder_cpu_work_us, 0, 0});
  }
  for (uint32_t i = 0; i < wcfg.background_threads; ++i) {
    const uint32_t id = wcfg.feeder_threads + i;
    tasks.push_back({id, false, i % std::max(1U, pcfg.numa_nodes), 0, wcfg.bg_burst_us, 0, 0});
  }

  // Event-driven multi-CPU runq simulation
  std::vector<uint64_t> cpu_free_at(cpus, 0);
  std::deque<uint32_t> feeder_q;
  std::deque<uint32_t> bg_q;
  std::deque<uint32_t> shared_q; // used in BaselineFair mode

  std::priority_queue<WakeEvent, std::vector<WakeEvent>, std::greater<WakeEvent>> wakeups;
  for (uint32_t i = 0; i < tasks.size(); ++i) {
    // Stagger initial wakeups slightly so queues build organically
    const uint64_t start = tasks[i].is_feeder ? (i * 220ULL) : (i * 50ULL);
    wakeups.push({start, i});
  }

  std::vector<uint64_t> feeder_waits;
  std::vector<uint64_t> bg_waits;
  uint64_t gpu_free_at = 0;
  uint64_t gpu_busy_us = 0;
  uint64_t last_bg_dispatch_us = 0;
  uint32_t feeder_burst = 0;
  uint64_t clock_us = 0;

  auto enqueue_task = [&](uint32_t idx, uint64_t now) {
    tasks[idx].enqueued_us = now;
    if (mode == PolicyMode::BaselineFair) {
      shared_q.push_back(idx);
    } else if (tasks[idx].is_feeder) {
      feeder_q.push_back(idx);
    } else {
      bg_q.push_back(idx);
    }
  };

  auto has_queued = [&]() {
    return mode == PolicyMode::BaselineFair ? !shared_q.empty() : (!feeder_q.empty() || !bg_q.empty());
  };

  while (clock_us < wcfg.sim_duration_us) {
    // Drain all wakeups at or before current clock
    while (!wakeups.empty() && wakeups.top().time_us <= clock_us) {
      const auto ev = wakeups.top();
      wakeups.pop();
      enqueue_task(ev.task_idx, ev.time_us);
    }

    // Dispatch queued tasks onto every CPU currently free at clock_us
    bool dispatched_any = false;
    for (uint32_t c = 0; c < cpus && has_queued(); ++c) {
      if (cpu_free_at[c] > clock_us) continue;

      uint32_t idx = 0;
      if (mode == PolicyMode::BaselineFair) {
        idx = shared_q.front();
        shared_q.pop_front();
      } else {
        const uint32_t cpu_node = c / cpus_per_node;
        const bool bg_starved =
            !bg_q.empty() && (clock_us >= last_bg_dispatch_us + pcfg.starve_threshold_us);
        const bool burst_yield = !bg_q.empty() && feeder_burst >= pcfg.max_feeder_burst;

        if (!feeder_q.empty() && !bg_starved && !burst_yield) {
          idx = feeder_q.front();
          feeder_q.pop_front();
          ++feeder_burst;
          if (cpu_node == pcfg.gpu_numa_node) res.numa_local_hits++;
        } else if (!bg_q.empty()) {
          // Pick background task with lowest vtime for fairness
          auto best_it = bg_q.begin();
          for (auto it = bg_q.begin(); it != bg_q.end(); ++it) {
            if (tasks[*it].vtime_us < tasks[*best_it].vtime_us) best_it = it;
          }
          idx = *best_it;
          bg_q.erase(best_it);
          last_bg_dispatch_us = clock_us;
          if (bg_starved || burst_yield) res.anti_starve_yields++;
          feeder_burst = 0;
        } else {
          idx = feeder_q.front();
          feeder_q.pop_front();
          ++feeder_burst;
        }
      }

      auto& t = tasks[idx];
      const uint64_t wait_us = clock_us >= t.enqueued_us ? (clock_us - t.enqueued_us) : 0;
      if (t.is_feeder) {
        feeder_waits.push_back(wait_us);
        res.feeder_log2_hist[log2_bucket(wait_us)]++;
      } else {
        bg_waits.push_back(wait_us);
      }

      const uint64_t slice =
          mode == PolicyMode::BaselineFair
              ? pcfg.bg_slice_us
              : (t.is_feeder ? pcfg.feeder_slice_us : pcfg.bg_slice_us);
      // Slight cache locality bonus when feeder runs on GPU-local NUMA node
      const uint32_t cpu_node = c / cpus_per_node;
      const uint64_t work =
          (mode == PolicyMode::FluxSched && t.is_feeder && cpu_node == pcfg.gpu_numa_node)
              ? (t.remaining_us * 95) / 100
              : t.remaining_us;
      const uint64_t run_us = std::min(work, slice);
      const uint64_t finish_us = clock_us + run_us;

      cpu_free_at[c] = finish_us;
      t.total_cpu_us += run_us;
      t.vtime_us += run_us;
      dispatched_any = true;

      if (run_us >= work) {
        if (t.is_feeder) {
          // Feeder submits batch to GPU stream and wakes when GPU kernel finishes
          const uint64_t gpu_start = std::max(finish_us, gpu_free_at);
          const uint64_t gpu_end = gpu_start + wcfg.gpu_exec_us;
          if (gpu_start < wcfg.sim_duration_us) {
            gpu_busy_us += std::min(gpu_end, wcfg.sim_duration_us) - gpu_start;
            res.gpu_batches_launched++;
          }
          gpu_free_at = gpu_end;
          t.remaining_us = wcfg.feeder_cpu_work_us;
          if (gpu_end < wcfg.sim_duration_us) wakeups.push({gpu_end, idx});
        } else {
          // Background CPU-intensive worker immediately queues another work slice
          t.remaining_us = wcfg.bg_burst_us;
          if (finish_us < wcfg.sim_duration_us) wakeups.push({finish_us, idx});
        }
      } else {
        t.remaining_us = work - run_us;
        if (finish_us < wcfg.sim_duration_us) wakeups.push({finish_us, idx});
      }
    }

    // Advance clock to next CPU completion or next wakeup event
    uint64_t next_t = wcfg.sim_duration_us;
    if (has_queued()) {
      for (uint64_t cf : cpu_free_at) {
        if (cf > clock_us) next_t = std::min(next_t, cf);
      }
    }
    if (!wakeups.empty()) {
      next_t = std::min(next_t, wakeups.top().time_us);
    }
    if (next_t <= clock_us) {
      if (!dispatched_any) break;
      clock_us += 1;
    } else {
      clock_us = next_t;
    }
  }

  res.feeder_sched_latency = summarize(std::move(feeder_waits));
  res.bg_sched_latency = summarize(std::move(bg_waits));
  res.gpu_utilization_pct =
      100.0 * static_cast<double>(gpu_busy_us) / static_cast<double>(wcfg.sim_duration_us);
  // Assume 16 batched tokens emitted per GPU decode step
  res.tokens_per_sec =
      (static_cast<double>(res.gpu_batches_launched) * 16.0) / (wcfg.sim_duration_us / 1e6);

  std::vector<uint64_t> bg_cpu;
  for (const auto& t : tasks) {
    if (!t.is_feeder) bg_cpu.push_back(t.total_cpu_us);
  }
  res.bg_fairness_jain = jains_fairness(bg_cpu);
  return res;
}

std::string format_comparison(const BenchmarkResult& base, const BenchmarkResult& flux) {
  std::ostringstream os;
  os << std::fixed << std::setprecision(2);
  os << "====================================================================\n";
  os << " FluxSched // GPU-Aware sched_ext Policy Comparison\n";
  os << "====================================================================\n";
  os << std::left << std::setw(30) << "Metric" << std::setw(18) << "Baseline (Fair)"
     << std::setw(18) << "FluxSched (SCX)" << "\n";
  os << "--------------------------------------------------------------------\n";
  os << std::setw(30) << "GPU Utilization (%)" << std::setw(18) << base.gpu_utilization_pct
     << std::setw(18) << flux.gpu_utilization_pct << "\n";
  os << std::setw(30) << "Throughput (tok/s)" << std::setw(18) << base.tokens_per_sec
     << std::setw(18) << flux.tokens_per_sec << "\n";
  os << std::setw(30) << "Feeder Sched p50 (us)" << std::setw(18) << base.feeder_sched_latency.p50_us
     << std::setw(18) << flux.feeder_sched_latency.p50_us << "\n";
  os << std::setw(30) << "Feeder Sched p95 (us)" << std::setw(18) << base.feeder_sched_latency.p95_us
     << std::setw(18) << flux.feeder_sched_latency.p95_us << "\n";
  os << std::setw(30) << "Feeder Sched p99 (us)" << std::setw(18) << base.feeder_sched_latency.p99_us
     << std::setw(18) << flux.feeder_sched_latency.p99_us << "\n";
  os << std::setw(30) << "BG Fairness (Jain 0-1)" << std::setw(18) << base.bg_fairness_jain
     << std::setw(18) << flux.bg_fairness_jain << "\n";
  os << std::setw(30) << "Anti-Starve Yields" << std::setw(18) << base.anti_starve_yields
     << std::setw(18) << flux.anti_starve_yields << "\n";
  os << "====================================================================\n";
  return os.str();
}

} // namespace fluxsched

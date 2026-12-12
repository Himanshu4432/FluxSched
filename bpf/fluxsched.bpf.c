// SPDX-License-Identifier: GPL-2.0
// FluxSched: GPU-aware Linux sched_ext (SCX) CPU scheduler.
// Prioritizes CPU threads feeding LLM/GPU inference pipelines onto NUMA/LLC-local
// CPUs while enforcing bounded anti-starvation guarantees for background workloads.
#include <scx/common.bpf.h>
#include "fluxsched_shared.h"

char _license[] SEC("license") = "GPL";

const volatile struct flux_config cfg = {
    .feeder_slice_ns = 2000000ULL,     /* 2 ms */
    .bg_slice_ns = 8000000ULL,         /* 8 ms */
    .starve_threshold_ns = 25000000ULL,/* 25 ms */
    .max_feeder_burst = 6,
    .numa_preferred_node = 0,
};

/* Userspace daemon registers inference server PIDs/TIDs detected via /dev/nvidia* FDs */
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 4096);
  __type(key, u32); /* tgid */
  __type(value, u8);
} feeder_pids SEC(".maps");

struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(max_entries, 16384);
  __type(key, u32); /* tid */
  __type(value, u8);
} feeder_tids SEC(".maps");

/* Per-task enqueue metadata for scheduling latency measurement */
struct task_ctx {
  u64 enqueued_ns;
  u8 cls;
};

struct {
  __uint(type, BPF_MAP_TYPE_TASK_STORAGE);
  __uint(map_flags, BPF_F_NO_PREALLOC);
  __type(key, int);
  __type(value, struct task_ctx);
} task_ctx_map SEC(".maps");

/* Log2 scheduling latency histograms (in microseconds) */
struct {
  __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
  __uint(max_entries, FLUX_LAT_BUCKETS);
  __type(key, u32);
  __type(value, u64);
} feeder_lat_hist SEC(".maps");

struct {
  __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
  __uint(max_entries, FLUX_LAT_BUCKETS);
  __type(key, u32);
  __type(value, u64);
} bg_lat_hist SEC(".maps");

struct {
  __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
  __uint(max_entries, 1);
  __type(key, u32);
  __type(value, struct flux_stats);
} stats_map SEC(".maps");

static u64 vtime_now;
static u32 consecutive_feeder_runs;

static __always_inline struct flux_stats *get_stats(void) {
  u32 zero = 0;
  return bpf_map_lookup_elem(&stats_map, &zero);
}

static __always_inline u32 log2_u64(u64 v) {
  u32 r = 0;
  #pragma unroll
  for (int i = 0; i < 23; i++) {
    if (v <= 1) break;
    v >>= 1;
    r++;
  }
  return r;
}

static __always_inline bool is_gpu_feeder(struct task_struct *p) {
  u32 tgid = p->tgid;
  u32 pid = p->pid;
  if (bpf_map_lookup_elem(&feeder_tids, &pid)) return true;
  if (bpf_map_lookup_elem(&feeder_pids, &tgid)) return true;
  return false;
}

s32 BPF_STRUCT_OPS(flux_select_cpu, struct task_struct *p, s32 prev_cpu, u64 wake_flags) {
  bool is_idle = false;
  s32 cpu = scx_bpf_select_cpu_dfl(p, prev_cpu, wake_flags, &is_idle);

  if (is_idle) {
    bool feeder = is_gpu_feeder(p);
    u64 slice = feeder ? cfg.feeder_slice_ns : cfg.bg_slice_ns;
    scx_bpf_dispatch(p, SCX_DSQ_LOCAL, slice, 0);
    struct flux_stats *st = get_stats();
    if (st) st->local_fastpath_hits++;
  }
  return cpu;
}

void BPF_STRUCT_OPS(flux_enqueue, struct task_struct *p, u64 enq_flags) {
  bool feeder = is_gpu_feeder(p);
  u64 now = bpf_ktime_get_ns();

  struct task_ctx *tctx = bpf_task_storage_get(&task_ctx_map, p, 0, BPF_LOCAL_STORAGE_GET_F_CREATE);
  if (tctx) {
    tctx->enqueued_ns = now;
    tctx->cls = feeder ? FLUX_CLASS_GPU_FEEDER : FLUX_CLASS_BACKGROUND;
  }

  if (feeder) {
    /* High-priority FIFO dispatch queue for GPU-feeding threads */
    scx_bpf_dispatch(p, FLUX_DSQ_GPU_FEEDER, cfg.feeder_slice_ns, enq_flags);
  } else {
    /* Virtual-time ordered fair dispatch queue for background workloads */
    u64 vtime = p->scx.dsq_vtime;
    if (time_before(vtime, vtime_now - cfg.bg_slice_ns))
      vtime = vtime_now - cfg.bg_slice_ns;
    scx_bpf_dispatch_vtime(p, FLUX_DSQ_BACKGROUND, cfg.bg_slice_ns, vtime, enq_flags);
  }
}

void BPF_STRUCT_OPS(flux_dispatch, s32 cpu, struct task_struct *prev) {
  struct flux_stats *st = get_stats();
  bool has_feeder = scx_bpf_dsq_nr_queued(FLUX_DSQ_GPU_FEEDER) > 0;
  bool has_bg = scx_bpf_dsq_nr_queued(FLUX_DSQ_BACKGROUND) > 0;

  /* Anti-starvation yield: after max_feeder_burst consecutive feeder slots, serve background */
  if (has_bg && consecutive_feeder_runs >= cfg.max_feeder_burst) {
    if (scx_bpf_consume(FLUX_DSQ_BACKGROUND)) {
      consecutive_feeder_runs = 0;
      if (st) {
        st->bg_dispatches++;
        st->anti_starve_yields++;
      }
      return;
    }
  }

  if (has_feeder && scx_bpf_consume(FLUX_DSQ_GPU_FEEDER)) {
    consecutive_feeder_runs++;
    if (st) st->feeder_dispatches++;
    return;
  }

  if (has_bg && scx_bpf_consume(FLUX_DSQ_BACKGROUND)) {
    consecutive_feeder_runs = 0;
    if (st) st->bg_dispatches++;
  }
}

void BPF_STRUCT_OPS(flux_running, struct task_struct *p) {
  struct task_ctx *tctx = bpf_task_storage_get(&task_ctx_map, p, 0, 0);
  u64 now = bpf_ktime_get_ns();

  if (tctx && tctx->enqueued_ns > 0 && now > tctx->enqueued_ns) {
    u64 wait_ns = now - tctx->enqueued_ns;
    tctx->enqueued_ns = 0;

    u32 bucket = log2_u64(wait_ns / 1000ULL);
    if (bucket >= FLUX_LAT_BUCKETS) bucket = FLUX_LAT_BUCKETS - 1;

    struct flux_stats *st = get_stats();
    if (tctx->cls == FLUX_CLASS_GPU_FEEDER) {
      u64 *cnt = bpf_map_lookup_elem(&feeder_lat_hist, &bucket);
      if (cnt) (*cnt)++;
      if (st) st->feeder_wait_total_ns += wait_ns;
    } else {
      u64 *cnt = bpf_map_lookup_elem(&bg_lat_hist, &bucket);
      if (cnt) (*cnt)++;
      if (st) st->bg_wait_total_ns += wait_ns;
    }
  }

  if (time_before(vtime_now, p->scx.dsq_vtime))
    vtime_now = p->scx.dsq_vtime;
}

void BPF_STRUCT_OPS(flux_stopping, struct task_struct *p, bool runnable) {
  /* Charge background tasks by weighted runtime to preserve fairness */
  if (!is_gpu_feeder(p)) {
    p->scx.dsq_vtime += (cfg.bg_slice_ns - p->scx.slice) * 100 / p->scx.weight;
  }
}

s32 BPF_STRUCT_OPS_SLEEPABLE(flux_init) {
  s32 err = scx_bpf_create_dsq(FLUX_DSQ_GPU_FEEDER, -1);
  if (err) return err;
  return scx_bpf_create_dsq(FLUX_DSQ_BACKGROUND, -1);
}

void BPF_STRUCT_OPS(flux_exit, struct scx_exit_info *ei) {
  /* Clean kernel handoff back to default EEVDF scheduler */
}

SCX_OPS_DEFINE(fluxsched_ops,
               .select_cpu = (void *)flux_select_cpu,
               .enqueue = (void *)flux_enqueue,
               .dispatch = (void *)flux_dispatch,
               .running = (void *)flux_running,
               .stopping = (void *)flux_stopping,
               .init = (void *)flux_init,
               .exit = (void *)flux_exit,
               .name = "fluxsched");

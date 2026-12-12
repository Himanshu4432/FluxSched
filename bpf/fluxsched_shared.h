#ifndef FLUXSCHED_SHARED_H
#define FLUXSCHED_SHARED_H

#ifdef __BPF__
typedef unsigned char u8;
typedef unsigned int u32;
typedef unsigned long long u64;
#else
#include <stdint.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#endif

#define FLUX_DSQ_GPU_FEEDER 100ULL
#define FLUX_DSQ_BACKGROUND 200ULL
#define FLUX_LAT_BUCKETS 24

enum flux_task_class {
  FLUX_CLASS_BACKGROUND = 0,
  FLUX_CLASS_GPU_FEEDER = 1,
};

struct flux_config {
  u64 feeder_slice_ns;        /* responsive timeslice for GPU feeder workers (default 2 ms) */
  u64 bg_slice_ns;            /* timeslice for background compute tasks (default 8 ms) */
  u64 starve_threshold_ns;    /* promote background queue if oldest waits beyond threshold */
  u32 max_feeder_burst;       /* max consecutive feeder dispatches before yielding 1 bg slot */
  u32 numa_preferred_node;    /* preferred NUMA node local to GPU PCIe root complex */
};

struct flux_stats {
  u64 feeder_dispatches;
  u64 bg_dispatches;
  u64 local_fastpath_hits;
  u64 anti_starve_yields;
  u64 feeder_wait_total_ns;
  u64 bg_wait_total_ns;
};

#endif /* FLUXSCHED_SHARED_H */

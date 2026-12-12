# FluxSched

**GPU-Aware Linux `sched_ext` CPU Scheduler**

FluxSched solves a common LLM/GPU serving bottleneck: an expensive GPU sits idle because the CPU threads preparing its next batch or launching CUDA kernels are stuck behind CPU-intensive background workloads in the Linux run-queue.

Using Linux 6.12+ **`sched_ext` (`SCX`)**, FluxSched splits runnable tasks across dedicated dispatch queues, keeps GPU-feeder threads responsive on NUMA-local CPUs, and enforces bounded anti-starvation budgets so background tasks retain fair progress.

---

## Architecture

```
                ┌──────────────────────────────────────┐
                │ Userspace Classifier (/proc/<pid>/fd)│
                │ Detects /dev/nvidia*, /dev/kfd, &    │
                │ inference server workers             │
                └──────────────────┬───────────────────┘
                                   │ BPF hash maps (feeder_pids / feeder_tids)
                                   ▼
┌─────────────────────────────────────────────────────────────────────────┐
│                  Linux Kernel sched_ext (bpf/fluxsched.bpf.c)           │
│                                                                         │
│  select_cpu() ──► idle LLC/NUMA CPU? ──► SCX_DSQ_LOCAL fastpath         │
│       │                                                                 │
│  enqueue() ────┬──► GPU Feeder Task ──► FLUX_DSQ_GPU_FEEDER (2 ms FIFO) │
│                └──► Background Task ──► FLUX_DSQ_BACKGROUND (vtime)     │
│                                                                         │
│  dispatch() ───► Priority consume + anti-starvation burst yield budget  │
│  running()  ───► Per-CPU log2 scheduling latency histograms             │
└─────────────────────────────────────────────────────────────────────────┘
```

## Capabilities

- **Dual-DSQ `sched_ext` Policy (`bpf/fluxsched.bpf.c`):**
  - `FLUX_DSQ_GPU_FEEDER`: Low-latency FIFO queue with responsive 2 ms slices for inference worker threads.
  - `FLUX_DSQ_BACKGROUND`: Weighted virtual-time (`vtime`) ordered queue for CPU-bound background jobs.
  - **Idle Fast-Path & NUMA Locality:** `flux_select_cpu` dispatches directly onto idle LLC-local CPUs without global queue contention.
  - **Starvation Prevention:** Bounded consecutive feeder burst limit (`max_feeder_burst`) plus aging thresholds ensure background tasks are never starved.
  - **In-Kernel Telemetry:** Tracks per-class log2 scheduling latency histograms (`feeder_lat_hist`, `bg_lat_hist`) and dispatch counters in per-CPU BPF maps.
- **Automatic Inference Worker Detection (`src/classifier.cpp`):** Scans Linux `/proc/<pid>/fd` for open `/dev/nvidia*`, `/dev/dri/renderD*`, or `/dev/kfd` device descriptors alongside process `comm` matching.
- **Deterministic Policy Benchmark (`src/policy.cpp`):** Reproducibly compares equal-share baseline scheduling against FluxSched under CPU oversubscription, measuring GPU utilization, tokens/sec, P50/P95/P99 feeder scheduling latency, and background **Jain's fairness index**.

## Build & Run

### Quick build & benchmark (Linux / macOS / MinGW Windows)
```bash
make test
make
./fluxsched bench --feeders 4 --bg 24 --cpus 8 --duration-ms 400
```

### Linux 6.12+ `sched_ext` kernel build
```bash
# Requires Linux 6.12+ with CONFIG_SCHED_CLASS_EXT=y, clang, bpftool, libbpf, and scx headers
make bpf
cmake -S . -B build -DFLUXSCHED_ENABLE_BPF=ON
cmake --build build -j
sudo ./build/fluxsched run --slice-us 2000 --starve-ms 25
```

## Related Projects
- **[GPUTrace](https://github.com/Himanshu4432/GPUTrace)** — eBPF + CUPTI profiler that surfaces CPU feeder starvation behind GPU idle bubbles
- **[Inferloom](https://github.com/Himanshu4432/Inferloom)** — C++/CUDA LLM inference engine

## License
MIT (userspace) / GPL-2.0 (`bpf/fluxsched.bpf.c` as required by Linux BPF `sched_ext`) — Himanshu Kumar Suman

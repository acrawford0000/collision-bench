# Collision Bench performance report

Collision Bench v1.0.2 fixes stale contact counts, preserves exact frame ticks, and rejects unknown pointer kinds in both backends. Rust cut paused-world lock hold by 72–80% at 20,000 drawn bodies. Go changed paused-world lock hold by -21.9% at 80,000 bodies and +5.2% at 320,000. All 36 headless runs matched fingerprints and collision counts within each scene size.

## Live snapshot performance

Running simulation with 20,000 bodies drawn. Each pair reads before → after.

| Backend | Bodies | P95 hold µs | P95 wait µs | P95 call µs | Physics steps/s |
| --- | ---: | ---: | ---: | ---: | ---: |
| Rust / Tauri | 20,000 | 304.6 → 62.1 | 474.1 → 467.6 | 721.1 → 767.1 | 120.5 → 119.9 |
| Rust / Tauri | 80,000 | 284.4 → 63.8 | 3,012.9 → 3,200.8 | 3,196.5 → 3,307.4 | 120.6 → 119.9 |
| Go / Wails | 20,000 | 340.1 → 228.8 | 1,478.3 → 1,401.1 | 1,616.2 → 1,739.6 | 119.9 → 119.9 |
| Go / Wails | 80,000 | 306.2 → 191.5 | 5,928.3 → 5,509.7 | 6,066.1 → 5,870.5 | 120.2 → 119.9 |

At 80,000 bodies, the complete native request moved 3.20 → 3.31 ms in Rust and 6.07 → 5.87 ms in Go. The call includes time waiting for the solver and work after unlocking. The first fixed-interval sweep produced different lock waits, so the table uses staggered requests. Observed physics throughput stayed near its target.

## What changed the cost

P95 lock hold in microseconds on a paused world with 20,000 bodies drawn.

| Backend | Bodies | Before | Sampler only | After | Change |
| --- | ---: | ---: | ---: | ---: | ---: |
| Rust / Tauri | 80,000 | 206.0 | 114.4 | 41.5 | -79.9% |
| Rust / Tauri | 320,000 | 219.0 | 231.6 | 62.3 | -71.6% |
| Go / Wails | 80,000 | 228.8 | 219.4 | 178.7 | -21.9% |
| Go / Wails | 320,000 | 168.0 | 157.6 | 176.7 | +5.2% |

At 80,000 bodies, Rust moved 206.0 → 114.4 → 41.5 µs and Go moved 228.8 → 219.4 → 178.7 µs. The intermediate build isolates the effect of replacing one integer division per sampled body with a quotient and remainder computed once per frame. The final build also reuses pose storage and performs packet allocation and serialization after unlocking. The second change is measured as a group. Staging poses adds a copy, so a shorter critical section can still leave the complete call slower.

## Isolated solver performance

Headless runs used eight warm-up steps and 40 measured steps. The table reports medians of per-run mean and P95 step times. The same solver and inputs produced identical fingerprints, candidates, and contacts for each scene size across both engines and releases. The experiment changes live snapshot work, so the isolated timings serve as a regression check.

| Backend | Bodies | Workers | Mean step ms | Mean change | P95 step ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Rust / Tauri | 4,000 | 1 | 0.875 → 0.865 | -1.1% | 0.966 → 0.954 |
| Rust / Tauri | 80,000 | 8 | 4.040 → 4.108 | +1.7% | 4.573 → 4.434 |
| Rust / Tauri | 320,000 | 8 | 19.103 → 19.706 | +3.2% | 20.661 → 21.128 |
| Go / Wails | 4,000 | 1 | 1.440 → 1.441 | +0.1% | 1.582 → 1.584 |
| Go / Wails | 80,000 | 8 | 6.474 → 6.500 | +0.4% | 6.981 → 7.044 |
| Go / Wails | 320,000 | 8 | 28.529 → 28.756 | +0.8% | 30.867 → 31.725 |

## Correctness and idioms

Reset and resize clear contacts tied to the old scene. The frame protocol keeps the 48-byte header, pose stride and revision cache, with a version flag and a little-endian u32 tick. Rust decodes pointer tags into an enum, and Go validates a typed event and propagates errors through the Wails binding. Those changes address correctness. Go’s range-over-integer tests and new(value) conversion follow the Modern Go Guidelines. The conversion is outside the timed native frame path.

Regression coverage exercises reset and resize, ticks past 2²⁴ and at wrap, cached snapshots, pose ordering and invalid pointer tags. Rust also checks the grid against an all-pairs reference and confirms identical serial and parallel solver results.

## Benchmark method

Before is the source shipped in v1.0.1 at 318c1e8. The sampler-only build applies the index calculation in isolation. After is v1.0.2. Runs used Windows 10 x64 on a Ryzen 7 5800XT, Rust 1.100.1 with MSVC, and Go 1.27.4. Three repeats ran one process at a time with rotated order.

Frame measurements time the native backend directly with eight requested workers and full pose packets. After 100 warm-up requests, paused cases used 2,000 requests per run, and running cases used 180 at a 120 Hz target cadence with staggered request phases. The running scene settled for 500 ms before warm-up. Results are medians of per-run statistics. The timing uses Rust Instant and Go’s existing Windows performance counter. The native frame timings exclude WebView IPC and drawing. The exploratory sweep with 320,000 running bodies did not finish in the profiling window. That load is included in the paused and headless measurements.

[Per-run measurements](collision-benchmark-v1.0.2.json).

# Benchmark results

- [Go and Rust CPU sample](go-vs-rust-sample.json) includes worker counts, native step timings, and matched workload checks. Reproduce the comparison with [the desktop comparison script](../desktop/scripts/compare.ps1).
- [Bend/CUDA browser vs. Nuklear on the RTX 3070](rtx-3070-browser-vs-nuklear.txt) records live throughput, render cadence, the snapshot-consumer stall, and the isolated solver results. The [Nuklear build instructions](../bend-nuklear/README.md) document its repeatable report mode.
- [Go and Rust frame pacing in v1.0.1](desktop-frame-pacing-v1.0.1.md) compares Windows render FPS, frame intervals, and fresh snapshots before and after the display pacing fix.
- [Go and Rust desktop snapshot performance in v1.0.2](desktop-snapshots-v1.0.2.md) measures physics-lock hold time, native frame latency, and isolated solver parity. The sampler-only build isolates the effect of the index calculation.

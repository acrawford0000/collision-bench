# Collision Bench

Two desktop apps run the same Svelte interface and the same synthetic 2D rigid-body workload. Wails 3.1 runs the simulator in Go. Tauri 2.13 runs it in Rust. The included Windows builds are x64 and use the installed Microsoft Edge WebView2 Runtime.

## Use the desktop apps

1. Open either executable. The scene starts with 4,000 moving circles, oriented boxes, and triangles.
2. Click and drag a shape in the arena. The native solver applies a spring at the point you grabbed, so off-center drags can spin the body and push other shapes.
3. Apply an entity count from 100 to 1,000,000 or use the quick-add buttons. Increasing the count keeps the existing bodies and adds new ones. **Reset** starts a fresh scene at the current count. **Pause** and **Step** let you inspect individual ticks.
4. Set the worker limit. Set **Draw limit** to control the number of bodies sent for display or turn it off. Every simulated body still participates in collisions, including bodies outside the visible sample.
5. Use **Benchmark** for the current count or **Sweep ×2** to double the count up to the ceiling. Run the other app with matching settings, export JSON, and import it into either app. Selecting a result shows the latest matching run from the other backend. CSV contains all exported measurements.

Run one desktop app at a time for recorded comparisons. The live engine targets 120 fixed physics steps per second. If the solver exceeds its budget, the scene advances more slowly. Render FPS counts body frames drawn on the display cadence and render frame time is the P95 interval between those draws. Physics step reports elapsed native time per step and a rolling P95. Physics rate reports completed native steps per second.

## What is measured

- An isolated run creates an identical mixed-shape scene in each backend. It warms up, then measures a fixed number of steps with a monotonic clock. No frontend frames or pointer events run during timing. Native elapsed time includes the grid rebuild, collision queries, response, integration, and worker synchronization.
- P50 and P95 use the nearest rank of native step durations. Throughput is body updates divided by measured elapsed time. Desktop wall time includes setup, warm-up, native measurement, result generation, and the frontend round trip. **Measure IPC latency** separately measures 40 tiny native echoes after five warm-up echoes.
- The grid uses a tight cell range around each body and rejects candidates outside the sum of the bounding radii. Circle pairs have a fast path. Polygon contacts use the separating axis theorem, followed by an impulse with rotation and friction. Bodies keep packed pose, motion, and mass-property arrays, and both implementations reuse a double buffer through the measured loop.
- Go uses persistent goroutine workers. Rust uses a dedicated Rayon pool. Both implementations gather contacts from an immutable input buffer and write disjoint ranges into the output buffer. The grid rebuild is a serial phase and is timed separately. Small scenes use fewer than the requested workers to avoid scheduling more work than the scene can use.
- Candidate counts count directed narrow-phase work at the grid boundary, including candidates rejected by the bounding-radius test. The pair contact count divides directed contacts by two. Each result contains a fingerprint of the final positions, orientations, and velocities. The comparison checks the fingerprint and both counters.
- This is a synthetic single-pass impulse solver for throughput experiments. It uses discrete time steps and an approximate single-point contact for polygon pairs.

While the live viewport is visible, the shared renderer draws one WebGL 2 batch per browser animation frame and interpolates between the latest two compatible poses. Each fresh pose packet is uploaded once. Fresh poses per second measure new snapshots separately from render FPS and physics rate.

The viewport has one asynchronous snapshot request in flight. Native sends a small metrics header when the pose revision has already been consumed. Draw Off polls metrics at a low rate without packing poses. Wails serves snapshots through its in-process asset route, and Tauri returns raw IPC bytes. Isolated benchmarks suspend viewport draws and frame requests until the live scene resumes.

## Build on Windows

Install Node, Go, Rust with the MSVC toolchain, the Microsoft C++ Build Tools, and WebView2. The release was verified with Node 26.13.1, Go 1.27.4, and Rust 1.100.1. Lockfiles pin the resolved dependencies.

```powershell
.\scripts\build-windows.ps1
```

The script produces both desktop executables and both headless binaries in `bin`. Pass `-Desktop Wails`, `-Desktop Tauri`, or `-HeadlessOnly` to build a subset. The ordinary Wails CLI is optional for this project.

```powershell
.\scripts\compare.ps1 -Entities 4000,20000,80000,320000 -Workers 1,8 -Repetitions 3 -Steps 60 -Warmup 10
```

The comparison script alternates execution order, checks matching final states, and writes importable JSON to `bin/collision-comparison.json`. For a single native run, either `bin/bench-go.exe` or `bin/bench-rust.exe` accepts `--entities`, `--workers`, `--steps`, and `--warmup`.

Framework references [Wails frontend runtime](https://wails.io/reference/frontend-runtime/) and [Tauri commands and binary responses](https://v2.tauri.app/develop/calling-rust/).

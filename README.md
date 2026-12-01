# Collision Bench

Collision Bench is a synthetic 2D rigid-body benchmark for circles, oriented boxes, and triangles. Each Windows app supports interactive dragging, independent simulation and draw counts, and an isolated solver benchmark.

## Windows downloads

Get the three x64 builds from the [latest release](https://github.com/acrawford0000/collision-bench/releases/latest). Extract the archive and run the executable inside it.

| Build | Executable | Windows requirements |
| --- | --- | --- |
| [Go / Wails](https://github.com/acrawford0000/collision-bench/releases/latest/download/CollisionBench-Go-Wails-Windows-x64.zip) | **CollisionBench-Wails.exe** | Microsoft Edge WebView2 Runtime |
| [Rust / Tauri](https://github.com/acrawford0000/collision-bench/releases/latest/download/CollisionBench-Rust-Tauri-Windows-x64.zip) | **CollisionBench-Tauri.exe** | Microsoft Edge WebView2 Runtime |
| [Bend / CUDA with Nuklear](https://github.com/acrawford0000/collision-bench/releases/latest/download/CollisionBench-Bend-Nuklear-Windows-x64.zip) | **Bend-Nuklear.exe** | NVIDIA driver and hardware Direct3D 11. The included CUDA image was tested on the RTX 3070. |

Keep the Nuklear archive's **bin** directory beside its executable. Details for rebuilding the CUDA image on other architectures are in the [Bend/Nuklear instructions](bend-nuklear/README.md).

## Source and benchmarks

- [Go and Rust desktop source and build instructions](desktop/README.md). Both apps use the same Svelte frontend and run CPU implementations of the matched workload.
- [Bend/CUDA and Nuklear source and build instructions](bend-nuklear/README.md). The GPU solver keeps its body state and collision grid in VRAM, and the native window draws completed pose snapshots through Direct3D 11.
- [Benchmark data and methodology](benchmarks/README.md). The CPU comparisons and the RTX 3070 browser-versus-Nuklear comparison use their own workloads and timing criteria.


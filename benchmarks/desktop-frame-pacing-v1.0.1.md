# Desktop frame pacing in v1.0.1

Both desktop builds used to draw only when a different physics snapshot arrived. The shared frontend also checked a 120 Hz snapshot deadline during display callbacks. At smaller workloads, some requests transferred poses the renderer already had. At heavier loads, each completed snapshot exchange determined when the viewport could draw again.

The renderer now draws each visible animation frame while running and interpolates position and orientation between completed poses. It uploads each new pose packet once. Snapshot requests stay asynchronous with one in flight. Both engines send metrics alone when the pose revision is already available. The HUD displays fresh poses per second separately from render FPS and physics Hz.

## Windows measurements

The project reviewer measured both versions one at a time on an RTX 3070 at approximately 144 Hz in WebView2 158.0.4370.45. Each case used a 1.5-second warm-up and a 3.5-second sample. Render FPS counts actual WebGL body draw calls, and p95 is the interval between those calls. These are application timings.

| Build | Simulated / drawn | v1.0.0 FPS | v1.0.1 FPS | v1.0.0 / v1.0.1 p95 | v1.0.1 fresh poses/s | v1.0.1 physics Hz |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Go / Wails | 4,000 / 4,000 | 96.0 | 143.9 | 14.3 / 7.2 ms | 119.6 | 120.0 |
| Go / Wails | 50,000 / 6,000 | 111.1 | 143.9 | 14.2 / 7.3 ms | 119.4 | 120.0 |
| Go / Wails | 128,000 / 20,000 | 33.1 | 144.3 | 35.1 / 8.4 ms | 33.1 | 86.6 |
| Rust / Tauri | 4,000 / 4,000 | 100.9 | 144.0 | 20.7 / 7.2 ms | 119.7 | 120.0 |
| Rust / Tauri | 50,000 / 6,000 | 101.1 | 143.9 | 20.9 / 7.2 ms | 119.4 | 120.0 |
| Rust / Tauri | 128,000 / 20,000 | 66.2 | 144.1 | 21.1 / 8.1 ms | 63.9 | 119.0 |

Both updated builds drew on every sampled animation callback, with more than 400 interpolated frames per case. At the stress load, simulation and snapshot delivery still run more slowly than the display.

Tauri cadence was measured on the packaged executables. Wails cadence was measured using production-tag builds with WebView2 inspection enabled for the probe and byte-identical embedded frontend assets. The shipping Wails executable was also launched from a fresh extraction.

The reviewer exercised Pause, idle pause, one Step, mouse dragging and release, Draw Off, and recovery after the isolated benchmark. The isolated measurement recorded zero frame requests, body draws, pose uploads, and viewport resizes in both builds.

The headless engines matched final-state fingerprints and collision counts in all four checks at 4,000 and 20,000 bodies with one and eight requested workers.

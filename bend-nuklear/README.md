# Bend Collision Bench for Windows

Extract the entire archive and double-click **Bend-Nuklear.exe**. Keep the
two files in **bin** beside the app. The package uses Windows x64 (10 or 11),
hardware Direct3D 11, and an NVIDIA CUDA-capable driver. The bundled
SM 8.6 image was tested on an RTX 3070. Node.js, a browser, and CUDA Toolkit
installation are unnecessary on that configuration.

For a different CUDA architecture, install CUDA 12 and add its `bin`
directory to PATH. The resident engine will compile and cache the device image
beside itself. The package includes the SM 8.6 cache. The engine resolves that
cache using the Windows ANSI code page. Use an extraction path the current system
code page can represent.

## Controls

- Point to a body and drag with the left mouse button to apply the GPU spring.
- **Pause** stops the live solver. **Step** advances one fixed step while paused.
  Dragging while paused also advances one step per delivered drag update.
- Use **Apply** to resize the live scene and **Reset** to seed it again. The draw
  limit is independent of simulation count. **Off** keeps the solver running.
- **Benchmark** runs a fresh solver-only scene using the selected warm-up and
  measured step counts. **Sweep x2** repeats with increasing counts up to its
  ceiling. **Export CSV** saves every result in the session.
- The HUD shows completed solver steps per wall-clock second, fresh poses used
  by the renderer per second, render FPS, and p95 frame interval. Live physics
  steps run at full throughput using the original fixed simulation step.

The RTX 3070 report compares this build to the separate Bend/CUDA browser baseline.

## Rebuild

From an extracted package, install the MSYS2 MinGW64 GCC/G++ toolchain. Run
PowerShell from the package root.

```powershell
.\tools\build-native.ps1
```

Use `-MingwRoot 'C:\dev\msys64\mingw64'` for a non-default MSYS2 location. Nuklear
4.12.7 and its Direct3D 11 backend are vendored at commit
8868050f71eac83fe9f3ba95c953cfd291efcdb0 with their license. The native build
uses the resident engine and CUDA image from the Windows release. Copy the release's two bin files beside the source-built app, or rebuild the engine below.

To rebuild the engine as well, install Git, Bun, Node.js, LLVM clang 19 or
newer with LLD, and the Windows CUDA 12 Toolkit. Run the engine script on
the target NVIDIA GPU to compile its matching device cache. The build uses
Bend 2 at commit 6180be5b21c4af6895395b27ad3cde026909364e.

```powershell
git clone https://github.com/bendlang/bend.git C:\src\bend
git -C C:\src\bend checkout 6180be5b21c4af6895395b27ad3cde026909364e
.\tools\build-windows.ps1 -BendCheckout C:\src\bend -Clang C:\LLVM\bin\clang.exe
.\tools\build-native.ps1
```

Pass `-CudaRoot` when the CUDA 12 install is outside `CUDA_PATH`. If CUDA
headers and NVRTC were installed separately, also pass `-NvrtcInclude` and
`-NvrtcBin`. The Bend license is included.

## Verify on an RTX 3070

Close other physics benchmarks. Keep the test window in the foreground
and run one build at a time.

```powershell
$p = Start-Process .\Bend-Nuklear.exe -ArgumentList '--report native.json --arena-px 720' -PassThru -Wait
$p.ExitCode
Get-Content .\native.json
```

The report forces a clean 128,000-body scene with 20,000 drawn, a 5 s live
warm-up and 10 s live sample, a 1 s snapshot-consumer stall, and a fresh
600-step isolated run after 30 warm-up steps. The arena must fit on the
display at exactly 720 by 720 physical pixels. The native comparison uses
a body radius floor of 1.35 pixels, matching the browser at DPR 1. Use
`--trace <path>` on an ordinary launch to log control completions and sampled
pose changes during interaction. Optional `--count` and `--draw` set the
startup counts outside report mode.

To rebuild the small snapshot pilot, run
`.\tools\build-native.ps1 -Pilot` and launch **Bend-Pilot.exe** from PowerShell.
It writes **pilot.txt** in the working directory.

## Rendering and isolation

The renderer uses one Direct3D 11 instanced batch per body frame. Nuklear
draws the controls and HUD into the same native swap chain. DXGI's
waitable flip-model swap chain and synchronized present pace the window to
the display.

The retained CUDA engine owns both body buffers and the collision grid in
VRAM. It packs display poses on the GPU into the existing three-slot ring.
A separate CUDA copy stream transfers completed poses into pinned host
memory. The native frontend exchanges those packed poses with the engine
on a worker thread and uploads the newest pose batch for drawing. There is
at most one outstanding frame request and a single latest snapshot in
the worker mailbox.

The isolated benchmark drains the pending frame exchange and suspends
viewport drawing and snapshot requests. It runs the same solver kernels
against a freshly initialized scene before returning to the live scene.
Host timings include launch and synchronization overhead. CUDA event
timings describe the GPU step.


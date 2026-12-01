param(
    [Parameter(Mandatory)][string]$BendCheckout,
    [string]$Bun = 'bun.exe',
    [string]$Clang = 'clang.exe',
    [string]$MingwRoot = 'C:\msys64\mingw64',
    [string]$CudaRoot = $env:CUDA_PATH,
    [string]$NvrtcInclude,
    [string]$NvrtcBin
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$revision = git -C $BendCheckout rev-parse HEAD
if ($LASTEXITCODE -or $revision -ne '6180be5b21c4af6895395b27ad3cde026909364e') {
    throw 'Check out Bend commit 6180be5b21c4af6895395b27ad3cde026909364e before building the resident engine.'
}
$compiler = (Resolve-Path (Join-Path $BendCheckout 'bend2/main.ts')).Path
$bunPath = (Get-Command $Bun).Source
$clangPath = (Get-Command $Clang).Source
$mingw = (Resolve-Path $MingwRoot).Path
if (-not $CudaRoot) { throw 'Pass -CudaRoot or set CUDA_PATH to CUDA 12.' }
$cuda = (Resolve-Path $CudaRoot).Path
if (-not $NvrtcInclude) { $NvrtcInclude = Join-Path $cuda 'include' }
if (-not $NvrtcBin) { $NvrtcBin = Join-Path $cuda 'bin' }
$NvrtcInclude = (Resolve-Path $NvrtcInclude).Path
$NvrtcBin = (Resolve-Path $NvrtcBin).Path
$gcc = Get-ChildItem (Join-Path $mingw 'lib/gcc/x86_64-w64-mingw32') -Directory |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (-not $gcc) { throw 'Install the MSYS2 MinGW64 GCC package.' }
$build = (New-Item -ItemType Directory -Force (Join-Path $root 'bin/build')).FullName
$generated = Join-Path $build 'solver.c'
$device = Join-Path $build 'resident-device.cu'
$engine = Join-Path $root 'bin/BendPhysics.exe'

Push-Location (Split-Path $compiler)
try {
    & $bunPath $compiler (Join-Path $root 'physics/solver.bend') -o $generated
    if ($LASTEXITCODE) { throw 'Bend failed to compile the solver.' }
} finally { Pop-Location }

node (Join-Path $PSScriptRoot 'emit-device.mjs') $generated (Join-Path $root 'physics/kernels.cu') $device
if ($LASTEXITCODE) { throw 'The generated Bend solver is incompatible with the CUDA scalar ABI.' }
$env:Path = "$(Split-Path $clangPath);$NvrtcBin;$(Join-Path $mingw 'bin');$env:Path"
$flags = @('--target=x86_64-w64-windows-gnu', "--sysroot=$mingw", '-fuse-ld=lld', '-std=c11', '-O3',
    '-D__USE_MINGW_ANSI_STDIO=1', '-D_WIN32_WINNT=0x0A00', '-Wno-c23-extensions', "--embed-dir=$build",
    "-I$mingw/include", "-L$($gcc.FullName)", "-I$cuda/include", "-I$NvrtcInclude",
    (Join-Path $root 'physics/resident.c'), (Join-Path $cuda 'lib/x64/cuda.lib'), '-static', '-lwinpthread', '-o', $engine)
& $clangPath @flags
if ($LASTEXITCODE) { throw 'The CUDA host binary did not compile.' }
& $engine --compile-only
if ($LASTEXITCODE -or -not (Test-Path -LiteralPath "$engine.gpu")) { throw 'The CUDA image did not compile.' }


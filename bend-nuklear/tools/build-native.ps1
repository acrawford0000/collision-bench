param(
    [string]$MingwRoot = 'C:\msys64\mingw64',
    [switch]$Pilot
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$gcc = Join-Path $MingwRoot 'bin/gcc.exe'
$gxx = Join-Path $MingwRoot 'bin/g++.exe'
$build = (New-Item -ItemType Directory -Force (Join-Path $root 'build')).FullName
Push-Location $root
try {
    $common = @('-O3', '-DNDEBUG', '-DUNICODE', '-D_UNICODE', '-D_WIN32_WINNT=0x0A00')
    $sources = @('src/engine.cpp', 'src/graphics.cpp')
    if ($Pilot) {
        $sources += 'src/pilot.cpp'
        $exe = 'Bend-Pilot.exe'
    } else {
        & $gcc @common -std=c11 -c src/nuklear_backend.c -o "$build/nuklear_backend.o"
        if ($LASTEXITCODE) { throw 'The Nuklear backend did not compile.' }
        $sources += @('src/main.cpp', "$build/nuklear_backend.o")
        $exe = 'Bend-Nuklear.exe'
    }
    & $gxx @common -std=c++17 -Wall -Wextra -mwindows -municode -static @sources `
        -ld3d11 -ldxgi -ld3dcompiler -luuid -lgdi32 -lshell32 -lole32 -o $exe
    if ($LASTEXITCODE) { throw 'The Windows application did not compile.' }
} finally {
    Pop-Location
}


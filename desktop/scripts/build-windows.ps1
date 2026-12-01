param(
    [ValidateSet('Both', 'Wails', 'Tauri')]
    [string]$Desktop = 'Both',
    [switch]$HeadlessOnly
)

$ErrorActionPreference = 'Stop'
Set-Location (Join-Path $PSScriptRoot '..')
New-Item -ItemType Directory -Force 'bin' | Out-Null

function Invoke-Checked {
    param([string]$Command, [string[]]$CommandArgs)
    & $Command @CommandArgs
    if ($LASTEXITCODE -ne 0) {
        throw "$Command exited with status $LASTEXITCODE"
    }
}

if (-not $HeadlessOnly) {
    Invoke-Checked 'npm.cmd' @('ci', '--no-audit', '--no-fund')
    Invoke-Checked 'npm.cmd' @('run', 'build')
}

if ($Desktop -in 'Both', 'Wails') {
    Invoke-Checked 'go' @('build', '-trimpath', '-ldflags', '-s -w', '-o', 'bin/bench-go.exe', './cmd/bench-go')
    if (-not $HeadlessOnly) {
        Invoke-Checked 'go' @('build', '-tags', 'production', '-trimpath', '-ldflags', '-H=windowsgui -s -w', '-o', 'bin/CollisionBench-Wails.exe', '.')
    }
}

if ($Desktop -in 'Both', 'Tauri') {
    $cargoArgs = @('build', '--locked', '--release', '--manifest-path', 'src-tauri/Cargo.toml')
    if ($HeadlessOnly) {
        $cargoArgs += @('--no-default-features', '--bin', 'bench-rust')
    } else {
        $cargoArgs += @('--features', 'custom-protocol', '--bins')
    }
    Invoke-Checked 'cargo' $cargoArgs
    Copy-Item -LiteralPath 'src-tauri/target/release/bench-rust.exe' -Destination 'bin/bench-rust.exe'
    if (-not $HeadlessOnly) {
        Copy-Item -LiteralPath 'src-tauri/target/release/collision-bench-tauri.exe' -Destination 'bin/CollisionBench-Tauri.exe'
    }
}

Get-ChildItem -LiteralPath 'bin' -Filter '*.exe' | Select-Object Name, Length

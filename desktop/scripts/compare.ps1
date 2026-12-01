param(
    [ValidateRange(100, 1000000)]
    [int[]]$Entities = @(4000, 20000, 80000),
    [ValidateRange(1, 64)]
    [int[]]$Workers = @(1, [Math]::Max(1, [Math]::Min(8, [int]$env:NUMBER_OF_PROCESSORS))),
    [ValidateRange(1, 25)]
    [int]$Repetitions = 3,
    [ValidateRange(1, 1000)]
    [int]$Steps = 60,
    [ValidateRange(0, 120)]
    [int]$Warmup = 10,
    [string]$OutFile = (Join-Path $PSScriptRoot '../bin/collision-comparison.json')
)

$ErrorActionPreference = 'Stop'
$bin = Join-Path $PSScriptRoot '../bin'
$engines = @(
    (Join-Path $bin 'bench-go.exe'),
    (Join-Path $bin 'bench-rust.exe')
)
foreach ($file in $engines) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) {
        throw 'Build the headless binaries with scripts/build-windows.ps1 -HeadlessOnly first.'
    }
}

$runs = [Collections.Generic.List[object]]::new()
$matched = 0
$totalPairs = 0
foreach ($n in $Entities) {
    foreach ($w in ($Workers | Select-Object -Unique)) {
        for ($round = 0; $round -lt $Repetitions; $round++) {
            $first = $round % 2
            $pair = foreach ($i in @($first, (1 - $first))) {
                $json = & $engines[$i] --entities $n --workers $w --steps $Steps --warmup $Warmup
                if ($LASTEXITCODE -ne 0) { throw "A native benchmark failed with exit code $LASTEXITCODE" }
                $row = ConvertFrom-Json -InputObject $json
                Add-Member -InputObject $row -NotePropertyMembers @{
                    id = [Guid]::NewGuid().ToString()
                    date = [DateTimeOffset]::UtcNow.ToString('o')
                    source = 'headless'
                }
                $runs.Add($row)
                $row
            }
            $totalPairs++
            if ($pair[0].fingerprint -eq $pair[1].fingerprint -and
                $pair[0].contacts -eq $pair[1].contacts -and $pair[0].candidates -eq $pair[1].candidates) {
                $matched++
            } else {
                Write-Warning "Final state or collision counts differ at $n entities with $w requested workers."
            }
        }
        Write-Host "Finished $n entities, $w requested workers, $Repetitions repetitions per backend."
    }
}

$comparison = [ordered]@{
    version = 1
    machine = $env:PROCESSOR_IDENTIFIER
    logicalProcessors = [int]$env:NUMBER_OF_PROCESSORS
    matchedPairs = $matched
    totalPairs = $totalPairs
    runs = $runs.ToArray()
}
$path = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutFile)
$json = ConvertTo-Json -InputObject $comparison -Depth 7
[IO.File]::WriteAllText($path, $json, [Text.UTF8Encoding]::new($false))
Write-Host "$matched/$totalPairs paired runs matched. Results saved to $path"

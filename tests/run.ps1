param(
    [string]$Bin = "$PSScriptRoot\..\bin\ARM64\Release",
    [string]$Output = "$PSScriptRoot\..\results",
    [ValidateRange(20000, 29999)][int]$Port = 20068,
    [int[]]$Clients = @(3, 5, 8),
    [ValidateRange(1, 20)][int]$Repeats = 3,
    [ValidateRange(1, 1000)][int]$Count = 100,
    [ValidateSet('all', 'bench', 'check')][string]$Mode = 'all'
)
$ErrorActionPreference = 'Stop'
if ($Clients | Where-Object { $_ -lt 2 -or $_ -gt 32 }) { throw 'Clients must be 2..32' }
$server = (Resolve-Path "$Bin\server.exe").Path
$client = (Resolve-Path "$Bin\client.exe").Path
$output = (New-Item -Path $Output -ItemType Directory -Force).FullName
Add-Type -Path "$PSScriptRoot\ChatTests.cs"

function With-Server($name, $lifetime, $timeout, $action) {
    $stdout = Join-Path $output "server-$name.log"
    $stderr = Join-Path $output "server-$name.err"
    $arguments = @('--port', $Port, '--run-ms', $lifetime, '--timeout-ms', $timeout)
    if ($name -eq 'bench') { $arguments += '--quiet' }
    $process = Start-Process $server $arguments -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    try {
        for ($i = 0; $i -lt 100; ++$i) {
            if (Select-String -Path $stdout -Pattern ' START ' -Quiet) { break }
            if ($process.HasExited) { throw (Get-Content $stdout -Raw) }
            Start-Sleep -Milliseconds 50
        }
        if ($i -eq 100) { throw 'Server startup timeout' }
        & $action
        if (!$process.WaitForExit($lifetime + 2000)) { throw 'Server shutdown timeout' }
        if ($process.ExitCode -ne 0 -or !(Select-String $stdout -Pattern ' STOP ' -Quiet)) {
            throw "Server did not exit cleanly; inspect $stdout"
        }
    } finally {
        if (!$process.HasExited) { Stop-Process -Id $process.Id }
        $process.Dispose()
    }
    if ((Get-Item $stderr).Length -eq 0) { Remove-Item -LiteralPath $stderr }
}

if ($Mode -in @('all', 'bench')) {
    $budget = [Math]::Min(600000, [Math]::Max(12000, ($Clients.Count * $Repeats * $Count * 4)))
    With-Server 'bench' $budget 5000 {
        foreach ($n in $Clients) {
            [ChatTests]::Bench($Port, 5000, $n, $Repeats, $Count, (Join-Path $output "bench-$n.csv"))
        }
    }
    $combined = foreach ($n in $Clients) { Import-Csv (Join-Path $output "bench-$n.csv") }
    $combined | Export-Csv (Join-Path $output 'benchmark.csv') -NoTypeInformation -Encoding UTF8
}

if ($Mode -in @('all', 'check')) {
    $checks = Join-Path $output 'checks.txt'
    With-Server 'check' 7000 1200 {
        [ChatTests]::Check($Port, 3500, $checks)
        & $client --port $Port --id 68 --count 3 --timeout-ms 2500 |
            Set-Content (Join-Path $output 'client-demo.log') -Encoding UTF8
        if ($LASTEXITCODE -ne 0) { throw 'Native client failed' }
        & $server --port $Port |
            Set-Content (Join-Path $output 'port-busy.log') -Encoding UTF8
        if ($LASTEXITCODE -ne 1) { throw 'Duplicate listener should fail' }
    }
    $checkLog = Join-Path $output 'server-check.log'
    if (!(Select-String $checkLog -Pattern 'id=4 .* CLOSE .*QUEUE_LIMIT' -Quiet)) {
        throw 'Slow client did not hit queue limit'
    }
    if (!(Select-String $checkLog -Pattern 'id=3 .* CLOSE .*WSA=10054' -Quiet)) {
        throw 'TCP reset was not logged as WSAECONNRESET'
    }
    Add-Content $checks 'PASS slow peer queue limit and WSAECONNRESET confirmed in server log'
    & $client --port $Port --id 68 --count 1 --timeout-ms 2500 |
        Set-Content (Join-Path $output 'server-offline.log') -Encoding UTF8
    if ($LASTEXITCODE -ne 1) { throw 'Client should report connection failure' }
    Add-Content $checks 'PASS native client smoke test, occupied port, unavailable server'
    Get-Content $checks
}

# Isolated GitHub Windows runner only; no user data or user game windows.
param([Parameter(Mandatory=$true)][string]$Executable)
$ErrorActionPreference = 'Stop'
$root = Join-Path $env:RUNNER_TEMP ('qwfg-runtime-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $root | Out-Null
$exe = Join-Path $root 'QWFG.exe'
Copy-Item -LiteralPath $Executable -Destination $exe
$rule = 'QWFG-audit-' + [guid]::NewGuid().ToString('N')
$fileSession = 'QWFGFile' + $PID
$netSession = 'QWFGNet' + $PID
$fileTrace = Join-Path $root 'file.etl'
$netTrace = Join-Path $root 'net.etl'
$processes = @()
$tcp = 0
$udp = 0
$fileStarted = $false
$netStarted = $false
$ruleCreated = $false
function Start-Trace($Name,$Provider,$Path) {
    & logman create trace $Name -p $Provider '0xffffffffffffffff' '5' -o $Path -ets | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "Could not start ETW provider $Provider" }
}
function Stop-Trace($Name) {
    & logman stop $Name -ets | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "Could not stop ETW session $Name" }
}
try {
    New-NetFirewallRule -DisplayName $rule -Direction Outbound -Action Block -Program $exe -Profile Any | Out-Null
    $ruleCreated = $true
    Start-Trace $fileSession 'Microsoft-Windows-Kernel-File' $fileTrace
    $fileStarted = $true
    Start-Trace $netSession 'Microsoft-Windows-Kernel-Network' $netTrace
    $netStarted = $true
    # Positive control for both collectors: local file and loopback connection.
    [IO.File]::WriteAllText((Join-Path $root 'control.txt'),'synthetic fixture')
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback,0)
    $client = [Net.Sockets.TcpClient]::new()
    try {
        $listener.Start()
        $client.Connect([Net.IPAddress]::Loopback,([Net.IPEndPoint]$listener.LocalEndpoint).Port)
        $server = $listener.AcceptTcpClient()
        try { $client.GetStream().WriteByte(42); [void]$server.GetStream().ReadByte() } finally { $server.Dispose() }
    } finally { $client.Dispose(); $listener.Stop() }
    # Baseline synthetic tests; never run a flagged download.
    foreach ($arg in @('--ui-test','--warp-test','--list-adapters')) {
        $p = Start-Process -FilePath $exe -ArgumentList $arg -WorkingDirectory $root -PassThru
        $processes += $p.Id
        $watch=[Diagnostics.Stopwatch]::StartNew()
        while (-not $p.HasExited) {
            if ($watch.Elapsed.TotalSeconds -gt 45) { $p.Kill(); throw "Timed out: $arg" }
            $tcp += @(Get-NetTCPConnection -OwningProcess $p.Id -ErrorAction SilentlyContinue).Count
            $udp += @(Get-NetUDPEndpoint -OwningProcess $p.Id -ErrorAction SilentlyContinue).Count
            Start-Sleep -Milliseconds 100
            $p.Refresh()
        }
        $p.WaitForExit()
        if ($arg -eq '--list-adapters' -and $p.ExitCode -eq 1) {
            Write-Host 'Adapter listing unavailable on this runner; failure-path diagnostics observed.'
        } elseif ($p.ExitCode -ne 0) { throw "QWFG test $arg failed: $($p.ExitCode)" }
        else { Write-Host "Runtime scenario passed: $arg" }
    }
} finally {
    try { if ($netStarted) { Stop-Trace $netSession } } finally {
        try { if ($fileStarted) { Stop-Trace $fileSession } } finally {
            if ($ruleCreated) { Remove-NetFirewallRule -DisplayName $rule }
        }
    }
}
function Read-TraceSummary($Path, [int[]]$TestPids) {
    $observed = 0; $controls = 0; $total = 0; $types=@{}; $namedPaths=0; $sensitivePaths=0
    Get-WinEvent -Path $Path -Oldest -ErrorAction Stop | ForEach-Object {
        $total++
        $eventPidSet = @([int]$_.ProcessId)
        [xml]$xml=$_.ToXml()
        foreach($item in @($xml.Event.EventData.Data)) {
            if ($item.Name -match '^(PID|ProcessID|ProcessId)$') {
                $n = 0
                if ([int]::TryParse([string]$item.'#text',[ref]$n)) { $eventPidSet += $n }
            }
        }
        if ($eventPidSet -contains $PID) { $controls++ }
        if (@($eventPidSet | Where-Object { $TestPids -contains $_ }).Count -gt 0) {
            $observed++
            $k = [string]$_.Id
            if (!$types.ContainsKey($k)) { $types[$k]=0 }
            $types[$k]++
            foreach ($data in @($xml.Event.EventData.Data)) {
                if ($data.Name -match '^(FileName|OpenPath|FilePath|Path|Name)$') {
                    $v=[string]$data.'#text'
                    if ($v -match '[\\/]') { $namedPaths++ }
                    if ($v -match '(?i)[\\/](User Data|Login Data|Cookies|Desktop|Documents|Downloads|Pictures|Credentials|\.ssh)[\\/]|cookies\.sqlite') { $sensitivePaths++ }
                }
            }
        }
    }
    [pscustomobject]@{Events=$total; ControlProcessEvents=$controls; QwfgEvents=$observed; NamedPathEvents=$namedPaths; SensitivePathEvents=$sensitivePaths; EventIds=$types}
}
$f = Read-TraceSummary $fileTrace $processes
$n = Read-TraceSummary $netTrace $processes
Write-Host ("FILE_ETW " + ($f | ConvertTo-Json -Compress -Depth 4))
Write-Host ("NETWORK_ETW " + ($n | ConvertTo-Json -Compress -Depth 4))
Write-Host "TCP endpoint observations=$tcp; UDP endpoint observations=$udp"
if ($f.ControlProcessEvents -eq 0 -or $f.QwfgEvents -eq 0 -or $n.ControlProcessEvents -eq 0) { throw 'ETW positive control/result incomplete; cannot claim monitored coverage' }
if ($f.SensitivePathEvents -ne 0) { throw 'Potential personal-file access marker; review required' }
if ($tcp -ne 0 -or $udp -ne 0 -or $n.QwfgEvents -ne 0) { throw 'QWFG networking observed; manual review required' }
$allowed=@('QWFG.exe','qwfg-benchmark.log','control.txt','file.etl','net.etl')
$unexpected=@(Get-ChildItem -LiteralPath $root -Recurse -Force -File | Where-Object { $_.DirectoryName -ne $root -or $_.Name -notin $allowed })
Write-Host "Unexpected persistent files inside isolated working directory: $($unexpected.Count)"
if ($unexpected.Count -ne 0) { throw 'Unexpected persistent file in audit directory' }
$log=Join-Path $root 'qwfg-benchmark.log'
if (Test-Path $log) {
    $txt=Get-Content -LiteralPath $log -Raw
    if ($txt -match 'unix_s=|[A-Za-z]:\\Users\\|@[^\s]+\.[A-Za-z]{2,}') { throw 'Unexpected private-looking diagnostic field' }
}
Write-Host 'Runtime audit passed (synthetic paths only; no actual gameplay).'

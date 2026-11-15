# Live mode: the engine on your PC's real network. Nothing is rerouted.
#   tshark (Windows, Npcap) captures your Wi-Fi traffic -> FIFO -> C++ engine in WSL2
#   the engine probes the busiest destinations hop by hop (Windows ICMP API),
#   builds the router graph and predicts / verifies its improvement over Dijkstra.
# Needs administrator rights (Npcap is restricted to admins); the script asks via UAC.
#   powershell -ExecutionPolicy Bypass -File engine\run_live.ps1 [-Minutes 30] [-AccessMbps 100] [-Iface Wi-Fi] [-NoBrowser]
# Stop: Ctrl+C here, or the "stop live run" button on the dashboard.
param([int]$Minutes = 30, [double]$AccessMbps = 100, [string]$Iface = "Wi-Fi", [switch]$NoBrowser)
$ErrorActionPreference = 'Stop'
# Any terminating error ends up here instead of silently closing the elevated window.
trap {
    Write-Host "`nERROR: $($_.Exception.Message)" -ForegroundColor Red
    Write-Host $_.ScriptStackTrace -ForegroundColor DarkGray
    try { Stop-Transcript | Out-Null } catch {}
    Write-Host "log: $env:TEMP\are_live_launcher.log"
    if ([Environment]::UserInteractive) { Read-Host "Press Enter to close" | Out-Null }
    exit 1
}

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    $a = "-NoExit -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Minutes $Minutes -AccessMbps $AccessMbps -Iface `"$Iface`""
    if ($NoBrowser) { $a += " -NoBrowser" }
    Write-Host "Asking for administrator rights (needed for packet capture)..."
    Start-Process powershell.exe -Verb RunAs -ArgumentList $a
    return
}

$env:WSL_UTF8 = '1'
$launcherLog = Join-Path $env:TEMP "are_live_launcher.log"
try { Start-Transcript -Path $launcherLog -Force | Out-Null } catch {}
$engine = (Resolve-Path $PSScriptRoot).Path
$toLinux = { param($p) "/mnt/" + $p.Substring(0, 1).ToLower() + ($p.Substring(2) -replace '\\', '/') }
$linux = & $toLinux $engine
$root = Split-Path $engine -Parent
$tshark = Join-Path $env:ProgramFiles "Wireshark\tshark.exe"
if (-not (Test-Path $tshark)) { throw "tshark not found at $tshark (install Wireshark + Npcap)" }
# skip the Microsoft Store "python.exe" stub in WindowsApps: it opens the Store and exits
$py = @(Get-Command python.exe -All -ErrorAction SilentlyContinue | Where-Object { $_.Source -notmatch 'WindowsApps' } |
        Select-Object -First 1 -ExpandProperty Source)[0]
if (-not $py) { throw "Windows python.exe not found (needed for the probe helper); install Python from python.org" }
$pyLinux = & $toLinux $py

# interface and this PC's addresses on it
$ad = Get-NetAdapter -Name $Iface -ErrorAction Stop
if ($ad.Status -ne 'Up') { throw "adapter $Iface is $($ad.Status)" }
$v4 = @(Get-NetIPAddress -InterfaceAlias $Iface -AddressFamily IPv4 -ErrorAction SilentlyContinue | ForEach-Object IPAddress)
$v6 = @(Get-NetIPAddress -InterfaceAlias $Iface -AddressFamily IPv6 -ErrorAction SilentlyContinue |
        Where-Object { $_.IPAddress -notlike 'fe80*' -and $_.AddressState -eq 'Preferred' } | ForEach-Object IPAddress)
$local = (@($v4) + @($v6)) -join ','
if (-not $local) { throw "no IP address on $Iface" }
$name = "live_" + (Get-Date -Format "yyyyMMdd_HHmmss")
$resultsWin = Join-Path $root "results\$name"
$results = & $toLinux $resultsWin
Write-Host "interface $Iface ($($ad.InterfaceDescription)), addresses: $local"
Write-Host "run: $name  (results\$name)"

$helper = "tr -d '\r' < '$linux/scripts/run_live.sh' > /tmp/are_live.sh"
Write-Host "== build (WSL) =="
wsl.exe -u root -- bash -c "$helper && bash /tmp/are_live.sh '$linux' build"
if ($LASTEXITCODE -ne 0) { throw "build failed" }
$fields = "$(wsl.exe -u root -- bash /tmp/are_live.sh $linux fields)".Trim()   # "$()" never null
if (-not $fields) { throw "could not read the tshark field list from live_engine" }

Write-Host "== engine (WSL) =="
$eng = Start-Process wsl.exe -NoNewWindow -PassThru -ArgumentList @(
    "-u", "root", "--", "bash", "/tmp/are_live.sh", $linux, "run", $results, $local, ($Minutes * 60),
    $AccessMbps, "`"$Iface`"", $pyLinux)
$fifo = "/tmp/are_live_tshark"
for ($i = 0; $i -lt 90; $i++) {
    wsl.exe -u root -- test -p $fifo
    if ($LASTEXITCODE -eq 0) { break }
    if ($eng.HasExited) { throw "engine exited early (see results\$name\engine.log)" }
    Start-Sleep -Seconds 1
}

Write-Host "== capture: tshark on $Iface -> $fifo =="
$err = Join-Path $env:TEMP "are_tshark.err"
$cmdFile = Join-Path $env:TEMP "are_tshark.cmd"
$line = "`"$tshark`" -i `"$Iface`" -l -n -f `"not broadcast and not multicast`" -T fields -E separator=/t -E occurrence=a -E aggregator=, $fields 2>`"$err`" | wsl.exe -u root -- sh -c `"cat > $fifo`""
Set-Content -Path $cmdFile -Value "@echo off`r`n$line" -Encoding ASCII
$cap = Start-Process cmd.exe -ArgumentList "/c `"$cmdFile`"" -PassThru -WindowStyle Hidden

if (-not $NoBrowser) {
    $url = "http://localhost:8090/live?run=$name"
    Start-Job -ScriptBlock { param($u)
        for ($i = 0; $i -lt 60; $i++) {
            try { Invoke-WebRequest -UseBasicParsing -TimeoutSec 2 http://localhost:8090/api/runs | Out-Null
                  Start-Process $u; return } catch { Start-Sleep -Seconds 1 } }
    } -ArgumentList $url | Out-Null
    Write-Host "dashboard: $url"
}

try {
    while (-not $eng.HasExited) {
        Start-Sleep -Seconds 2
        if ($cap.HasExited -and -not $eng.HasExited) {   # tshark dying while the engine runs is an error
            Write-Host "tshark stopped:" -ForegroundColor Yellow
            if (Test-Path $err) { Get-Content $err | Select-Object -Last 5 | Write-Host }
            break
        }
    }
} finally {
    if (-not $eng.HasExited) {
        Write-Host "stopping engine..."
        wsl.exe -u root -- pkill -TERM -f /root/are_build/live_engine
        $eng.WaitForExit(60000) | Out-Null
    }
    Get-CimInstance Win32_Process -Filter "Name='tshark.exe'" | Where-Object { $_.CommandLine -like '*-T fields*' } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    if (-not $cap.HasExited) { Stop-Process -Id $cap.Id -Force -ErrorAction SilentlyContinue }
    Write-Host "done. results: $resultsWin"
    try { Stop-Transcript | Out-Null } catch {}
}

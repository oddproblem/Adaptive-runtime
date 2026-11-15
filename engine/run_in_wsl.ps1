# Run the V3 testbed from Windows (needs WSL2 Ubuntu with the packages listed
# in README.md). The live dashboard opens at http://localhost:8090.
#   powershell -ExecutionPolicy Bypass -File run_in_wsl.ps1               # congestion
#   powershell -ExecutionPolicy Bypass -File run_in_wsl.ps1 loss          # link loss
#   powershell -ExecutionPolicy Bypass -File run_in_wsl.ps1 interactive   # you inject faults (30 min)
#   powershell -ExecutionPolicy Bypass -File run_in_wsl.ps1 dashboard     # browse finished runs
param([string]$Scenario = "congestion", [switch]$NoBrowser)
$env:WSL_UTF8 = '1'
$engine = (Resolve-Path $PSScriptRoot).Path
$drive = $engine.Substring(0,1).ToLower()
$linux = "/mnt/$drive" + ($engine.Substring(2) -replace '\\','/')

if (-not $NoBrowser) {
    # open the browser as soon as the dashboard answers
    Start-Job -ScriptBlock {
        for ($i = 0; $i -lt 240; $i++) {
            try { Invoke-WebRequest -UseBasicParsing -TimeoutSec 2 http://localhost:8090/api/runs | Out-Null
                  Start-Process "http://localhost:8090"; return } catch { Start-Sleep -Seconds 1 }
        }
    } | Out-Null
}
wsl.exe -u root -- bash -c "tr -d '\r' < '$linux/scripts/run.sh' > /tmp/are_run.sh && ARE_ENGINE_DIR='$linux' bash /tmp/are_run.sh $Scenario"

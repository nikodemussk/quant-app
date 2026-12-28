# Runs the whole desk on this PC: the C++ engine replaying a recorded day, the Java warm path, and the console.
#   .\run_desk.ps1                                   # 30 Jan 2019, the 45 round-7 names, 60x from 09:25
#   .\run_desk.ps1 -Day 20191230 -Speed 10 -StartAt 09:30
# The console asks for an account; the script says how to create the first ones. That part is UNTESTED on Windows.
# Needs JDK 21+ on the PATH (java -version). Ctrl+C stops everything.
param(
  [string]$Day = "20190130",
  [string]$Symbols = "INTC,CSCO,AMD,QQQ,PFE,T,BAC,CMCSA,SQQQ,GE,XLF,F,SIRI,ORCL,KO,VZ,WFC,C,GM,FCX,SNAP,NOK,HPQ,MDLZ,TWTR,JD,NIO,KR,MS,USB,SCHW,ZNGA,IWM,EEM,XLE,GDX,EFA,FXI,HYG,XLK,XLU,XLI,GLD,EWZ,XLV",
  [double]$Speed = 60,
  [string]$StartAt = "09:25",
  [int]$Port = 8080,
  [string]$TickStore = "file",  # or "questdb" if QuestDB is running (ILP on localhost:9009)
  [string]$Ingest = "on",       # information layer: on (calendars + live feeds shown), replay-only (no internet), off
  [string]$IngestAct = "replay",# replay: only the replay calendar acts; live: every source acts; off
  [string]$SecUserAgent = ""    # "Your Name you@example.com": the SEC requires it before EDGAR may be polled
)
if ($SecUserAgent -ne "") { $env:QA_SEC_USER_AGENT = $SecUserAgent }
$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot
# java -version writes to stderr; Windows PowerShell 5.1 turns that into an error under "Stop", so ask cmd to merge it.
$jvLine = (cmd /c "java -version 2>&1" | Select-Object -First 1)
$m = [regex]::Match([string]$jvLine, 'version "(\d+)')
if (-not $m.Success) { throw "Java not found on the PATH. Install a JDK 21 or newer (e.g. Temurin) and retry." }
$jv = [int]$m.Groups[1].Value
if ($jv -lt 21) { throw "The warm path needs Java 21 or newer (found $jv). Install a JDK 21+ and retry." }
Write-Host "Java $jv found"
$run = Join-Path $PSScriptRoot "run"
if (Test-Path $run) { Remove-Item -Recurse -Force (Join-Path $run "*.ring") -ErrorAction SilentlyContinue }
New-Item -ItemType Directory -Force $run | Out-Null
$d = $Day.Substring(0,4) + "-" + $Day.Substring(4,2) + "-" + $Day.Substring(6,2)
# Relative paths only: Windows PowerShell 5.1 does not quote arguments, and "D:\Quant App" has a space.
$engine = Start-Process -PassThru -NoNewWindow -FilePath "bin\windows\mm_engine.exe" -ArgumentList @(
  "--root", "data\itch\subsets\$Day", "--symbols", $Symbols, "--run-dir", "run", "--new-session", "1", "--speed", $Speed, "--start-at", $StartAt)
Start-Sleep -Milliseconds 800
$warm = Start-Process -PassThru -NoNewWindow -FilePath "java" -ArgumentList @(
  "-jar", "bin\warm\quant-warm.jar", "--run-dir", "run", "--port", $Port, "--console", "warm\console-dist",
  "--session-date", $d, "--tickstore", $TickStore, "--ingest", $Ingest, "--ingest-act", $IngestAct, "--tickstore-dir", "data\tickstore", "--instruments", "warm\config\instruments.csv")
Start-Sleep -Seconds 2
Start-Process "http://localhost:$Port"
Write-Host "Console: http://localhost:$Port   (Ctrl+C to stop engine and warm path)"
if (-not (Test-Path "data\auth\users.json")) {
  Write-Host "No accounts yet. In another terminal, from this folder (it asks for a password; no restart needed):"
  Write-Host "  java -cp bin\warm\quant-warm.jar com.quantapp.warm.auth.UserAdmin add NAME --role trader"
  Write-Host "Add a second person with --role approver: raising a limit needs two people. --role viewer may only look and kill."
}
try { Wait-Process -Id $engine.Id } finally {
  foreach ($p in @($warm, $engine)) { if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force } }
}

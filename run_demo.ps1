# Windows version of tools/demo.sh: builds, generates a synthetic day and runs the desk on it.
# UNTESTED: written alongside tools/demo.sh, which is the tested script; never run on Windows yet.
#   .\run_demo.ps1 [-Port 8080] [-Speed 60] [-Seed 42]
# Needs Visual Studio 2022 (Desktop C++), CMake 3.25+ and JDK 21+ on the PATH.
# The market is synthetic: PnL shown here is NOT evidence that the strategy makes money (docs/SYNTHETIC_MARKET.md).
param([int]$Port = 8080, [double]$Speed = 60, [int]$Seed = 42)
$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot
function Check($what) { if ($LASTEXITCODE -ne 0) { throw "$what failed" } }
$syms = "ZSIDX,ZSBNK,ZSTEL,ZSCAR,ZSOIL,ZSCHP,ZSBIO,ZSNET"
$data = "data\demo\seed$Seed"; $run = "run\demo"; $out = "warm\out"
New-Item -ItemType Directory -Force $data, $run, "$out\classes" | Out-Null
cmake -S . -B build-demo -G "Visual Studio 17 2022" -A x64 -DQA_TESTS=OFF; Check "cmake"
cmake --build build-demo --config Release --target mm_engine synth_market; Check "C++ build"
$src = Get-ChildItem -Recurse warm\src\main\java -Filter *.java | ForEach-Object { Resolve-Path -Relative $_.FullName }
javac --release 21 -d "$out\classes" $src; Check "javac"
jar --create --file "$out\quant-warm.jar" --main-class com.quantapp.warm.app.Bootstrap -C "$out\classes" .; Check "jar"
& build-demo\Release\synth_market.exe --root $data --seed $Seed; Check "generator"
@("date,time,zone,scope,kind,level,before_min,after_min,title",
  "2020-01-02,10:00,America/New_York,ALL,MACRO,2,1,3,Synthetic macro release (invented for the demo)") | Set-Content -Encoding ascii "$run\replay_events.csv"
Remove-Item "$run\*.ring", "$run\users.json" -ErrorAction SilentlyContinue
# Two throwaway accounts, new random passwords on every start: raising a limit needs a second person.
function New-Account($name, $role) {
  $b = New-Object byte[] 15
  $rng = [Security.Cryptography.RandomNumberGenerator]::Create(); $rng.GetBytes($b); $rng.Dispose()
  $pw = [Convert]::ToBase64String($b).Replace("+", "-").Replace("/", "_")
  $pw | & java -cp "$out\quant-warm.jar" com.quantapp.warm.auth.UserAdmin add $name --role $role --users "$run\users.json" --password-stdin | Out-Null
  Check "creating the account $name"
  $pw
}
$pw1 = New-Account "trader1" "trader"; $pw2 = New-Account "approver1" "approver"
$engine = $null; $warm = $null
try {
  $engine = Start-Process -PassThru -NoNewWindow -FilePath "build-demo\Release\mm_engine.exe" -ArgumentList @(
    "--root", $data, "--symbols", $syms, "--run-dir", $run, "--new-session", "1", "--speed", $Speed, "--start-at", "09:29")
  Start-Sleep -Milliseconds 800
  $warm = Start-Process -PassThru -NoNewWindow -FilePath "java" -ArgumentList @(
    "-jar", "$out\quant-warm.jar", "--run-dir", $run, "--port", $Port, "--console", "warm\console-dist", "--session-date", "2020-01-02",
    "--instruments", "$data\instruments.csv", "--replay-events", "$run\replay_events.csv", "--ingest", "replay-only",
    "--users", "$run\users.json", "--sessions-dir", "$run\sessions",
    "--tickstore-dir", "$run\tickstore", "--events-dir", "$run\events")
  Start-Sleep -Seconds 3
  Start-Process "http://localhost:$Port"
  Write-Host "Console: http://localhost:$Port   (Ctrl+C to stop). The market is synthetic; its PnL means nothing."
  Write-Host "Sign in: trader1 / $pw1   or   approver1 / $pw2   (valid for this run only)"
  Wait-Process -Id $engine.Id
} finally {
  foreach ($p in @($warm, $engine)) { if ($p -and -not $p.HasExited) { Stop-Process -Id $p.Id -Force } }
}

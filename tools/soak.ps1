# ============================================================
# VisionFlowPlatform soak (long-run stability) script - Windows / PowerShell
# ------------------------------------------------------------
# What it does: runs the soak test for N hours and watches
#   1) rounds keep growing (no stalling / no beat drift)
#   2) no failed rounds
#   3) process handle count / working set do NOT keep growing (leak signal)
#
# OP-070 low-load window support:
#   - Optional preflight host sample (total CPU load + free memory) and
#     forbidden-process guard before a long window starts.
#   - Optional -RecordJsonPath writes a machine-readable window record
#     (schema vfp-soak-window-v1) with request, preflight, artifacts,
#     CADENCE-BASELINE reading, report per-second trend summary and verdict.
#   - Defaults keep the old behavior: no CPU gate (MaxPreflightCpuPct=0),
#     no forbidden process list, no record file.
#
# Measured baseline (this repo, 25 s short run; read -> morphology -> blob -> formula -> counter):
#   2313 rounds / 92.5 rounds per second / 0 failed rounds / handles delta 1 / working set delta 0 MB
#   The short run only proves "no leak right now"; the 72h run covers long-term degradation.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File tools\soak.ps1                # default 72 hours
#   powershell -ExecutionPolicy Bypass -File tools\soak.ps1 -Hours 0.5    # half an hour
#   powershell -ExecutionPolicy Bypass -File tools\soak.ps1 -Hours 0.5 -CsvPath logs\soak_samples.csv
#     -> per-sample CSV: timestamp,elapsed_s,handles,working_set_mb (leak trend, easy to graph)
#   Hourly low-load window with structured record (recommended):
#     powershell -NoProfile -ExecutionPolicy Bypass -File tools\soak.ps1 -Hours 1 `
#       -CsvPath logs\soak_hour.csv -ReportPath logs\soak_hour_report.txt `
#       -RecordJsonPath logs\soak_hour_record.json `
#       -PreflightSeconds 5 -MaxPreflightCpuPct 40 -ForbidProcess "LeadSys Studio"
#
# Watch progress from another terminal while it runs:
#   Get-Content logs\soak_progress.txt -Wait
#
# Exit codes:
#   0 = PASS (all requested artifacts, including the record JSON, were written)
#   1 = FAIL (test exit nonzero or script-level finding)
#   2 = soak child timed out / exit code unavailable
#   3 = soak report missing (child exited 0 without producing the report)
#   4 = preflight BLOCKED (CPU/forbidden-process/artifact cleanup failure)
#   5 = record JSON was requested but could not be written (when no earlier failure code applies)
# Earlier nonzero codes take precedence over later ones; record_write_failed is still
# reported as a finding. Preflight BLOCKED always exits 4, even if its blocked record
# cannot be written (that write error is printed separately).
#
# NOTE: this file is intentionally **pure ASCII**. PowerShell 5.1 reads .ps1 as ANSI unless a BOM
# is present, so non-ASCII string literals can be mangled into parser errors (hit twice already).
# ============================================================

param(
    [double]$Hours = 72,             # run length in hours (fractions allowed)
    [string]$ProgressPath = "",      # progress file (default logs\soak_progress.txt, appended per second)
    [string]$ReportPath = "",        # report file (default logs\soak_report_<timestamp>.txt)
    [string]$CsvPath = "",           # optional sample CSV (handles / working set)
    [int]$SampleSeconds = 10,        # sample interval; lower it for a short smoke run
    [string]$TestExe = "",           # test executable (default build\bin\Release\soak_test.exe)
    [int]$PreflightSeconds = 3,      # seconds to sample host load before run (0 disables sampling)
    [double]$MaxPreflightCpuPct = 0, # 0 = record only; >0 = fail before start when avg load exceeds
    [string]$ForbidProcess = "",     # comma-separated process names that must not be running
    [string]$RecordJsonPath = "",    # optional machine-readable window record (vfp-soak-window-v1)
    [string]$OperatorNote = ""       # free-text note copied into the record
)

$ErrorActionPreference = "Continue"
$RepoRoot = Split-Path -Parent $PSScriptRoot
Set-Location $RepoRoot

function Write-RecordFile {
    param([string]$Path, $Record)
    if (-not $Path) { return $true }
    $tmpPath = $Path + ".tmp"
    try {
        if (Test-Path -LiteralPath $Path -PathType Container) {
            throw ("destination is a directory: {0}" -f $Path)
        }
        $dir = Split-Path -Parent $Path
        if ($dir -and -not (Test-Path -LiteralPath $dir)) {
            New-Item -ItemType Directory -Path $dir -Force -ErrorAction Stop | Out-Null
        }
        $json = $Record | ConvertTo-Json -Depth 8
        $utf8 = New-Object System.Text.UTF8Encoding($false)
        [System.IO.File]::WriteAllText($tmpPath, $json + "`n", $utf8)
        if (Test-Path -LiteralPath $Path) {
            Remove-Item -LiteralPath $Path -Force -ErrorAction Stop
        }
        [System.IO.File]::Move($tmpPath, $Path)
        Write-Host ("record   : {0}" -f $Path) -ForegroundColor Green
        return $true
    } catch {
        Write-Host ("ERROR: failed to write record JSON {0}: {1}" -f $Path, $_.Exception.Message) -ForegroundColor Red
        try {
            if (Test-Path -LiteralPath $tmpPath) {
                Remove-Item -LiteralPath $tmpPath -Force -ErrorAction Stop
            }
        } catch { }
        return $false
    }
}

function Remove-StaleArtifact {
    param([string]$Path, [string]$Label)
    if (-not $Path) { return $true }
    try {
        if (-not (Test-Path -LiteralPath $Path)) { return $true }
        if (Test-Path -LiteralPath $Path -PathType Container) {
            Write-Host ("ERROR: stale {0} path is a directory: {1}" -f $Label, $Path) -ForegroundColor Red
            return $false
        }
        Remove-Item -LiteralPath $Path -Force -ErrorAction Stop
        return $true
    } catch {
        Write-Host ("ERROR: failed to remove stale {0} {1}: {2}" -f $Label, $Path, $_.Exception.Message) -ForegroundColor Red
        return $false
    }
}

function Get-SoakReportReading {
    param([string]$Path, [int]$FallbackWarmupSec)
    $result = [pscustomobject][ordered]@{
        available = $false
        summary_parsed = $false
        samples_total = 0
        samples_post_warmup = 0
        seconds = $null
        rounds = $null
        rounds_per_s = $null
        base_rounds = $null
        last_rounds = $null
        failed_rounds = $null
        warmup_sec = $FallbackWarmupSec
        handles_base = $null
        handles_last = $null
        handles_delta = $null
        handles_peak = $null
        handles_slope_per_hour = $null
        working_set_mb_base = $null
        working_set_mb_last = $null
        working_set_mb_delta = $null
        working_set_mb_peak = $null
        working_set_mb_slope_per_hour = $null
    }
    if (-not $Path -or -not (Test-Path -LiteralPath $Path)) { return $result }
    $lines = @()
    try {
        $lines = @(Get-Content -LiteralPath $Path -Encoding UTF8)
    } catch {
        return $result
    }
    # Unicode escapes keep this file pure ASCII while matching soak_test.cpp's report text:
    # summary: \u957f\u7a33 18s\uff1a\u8f6e\u6b21 ... \u5931\u8d25\u8f6e\u6b21 0 | \u53e5\u67c4 a -> b (\u0394d, \u9884\u70ed Ws ...)
    # \u5de5\u4f5c\u96c6 x -> y MB (\u0394d)
    $summaryPattern = '^\u957f\u7a33\s+(\d+)s\uff1a\u8f6e\u6b21\s+(\d+)\uff08([0-9.]+)\s+\u8f6e/\u79d2\uff0c\u57fa\u7ebf\s+(\d+)\s*\u2192\s*\u672b\u6b21\s+(\d+)\uff09\s*\|\s*\u5931\u8d25\u8f6e\u6b21\s+(\d+)\s*\|\s*\u53e5\u67c4\s+(\d+)\s*\u2192\s*(\d+)\uff08\u0394(-?\d+)\uff0c\u9884\u70ed\s+(\d+)s\s*\u540e\u8d77\u7b97\uff09\s*\|\s*\u5de5\u4f5c\u96c6\s+(\d+)\s*\u2192\s*(\d+)\s*MB\uff08\u0394(-?\d+)\uff09'
    $samples = @()
    foreach ($line in $lines) {
        if ($line -match $summaryPattern) {
            $result.summary_parsed = $true
            $result.seconds = [int]$Matches[1]
            $result.rounds = [int64]$Matches[2]
            $result.rounds_per_s = [double]$Matches[3]
            $result.base_rounds = [int64]$Matches[4]
            $result.last_rounds = [int64]$Matches[5]
            $result.failed_rounds = [int64]$Matches[6]
            $result.handles_base = [int64]$Matches[7]
            $result.handles_last = [int64]$Matches[8]
            $result.handles_delta = [int64]$Matches[9]
            $result.warmup_sec = [int]$Matches[10]
            $result.working_set_mb_base = [double]$Matches[11]
            $result.working_set_mb_last = [double]$Matches[12]
            $result.working_set_mb_delta = [double]$Matches[13]
        } elseif ($line -match '^\s+(\d+)\t(\d+)\t(\d+)\t(\d+)\t(\d+)\s*$') {
            $samples += [pscustomobject]@{
                sec = [int]$Matches[1]
                rounds = [int64]$Matches[2]
                handles = [int64]$Matches[3]
                ws = [double]$Matches[4]
                failed = [int64]$Matches[5]
            }
        }
    }
    if ($samples.Count -gt 0) {
        $result.available = $true
        $result.samples_total = $samples.Count
        if (-not $result.summary_parsed) {
            # Fallback if a future report drops the summary line: derive window stats from samples.
            $baseRow = $samples[0]
            foreach ($r in $samples) {
                if ($r.sec -ge $FallbackWarmupSec) { $baseRow = $r; break }
            }
            $lastRow = $samples[$samples.Count - 1]
            $result.warmup_sec = $FallbackWarmupSec
            $result.handles_base = $baseRow.handles
            $result.handles_last = $lastRow.handles
            $result.handles_delta = [int64]($lastRow.handles - $baseRow.handles)
            $result.working_set_mb_base = $baseRow.ws
            $result.working_set_mb_last = $lastRow.ws
            $result.working_set_mb_delta = [math]::Round($lastRow.ws - $baseRow.ws, 1)
            $result.failed_rounds = $lastRow.failed
            $result.rounds = $lastRow.rounds
        }
        $warmup = [int]$result.warmup_sec
        $post = @($samples | Where-Object { $_.sec -ge $warmup })
        if ($post.Count -eq 0) { $post = $samples }
        $result.samples_post_warmup = $post.Count
        $result.handles_peak = [int64](($post | Measure-Object -Property handles -Maximum).Maximum)
        $result.working_set_mb_peak = [double](($post | Measure-Object -Property ws -Maximum).Maximum)
        if ($post.Count -ge 2) {
            $n = [double]$post.Count
            $sumX = 0.0; $sumYh = 0.0; $sumXyh = 0.0; $sumYw = 0.0; $sumXyw = 0.0; $sumXX = 0.0
            foreach ($r in $post) {
                $x = $r.sec / 3600.0
                $sumX += $x
                $sumXX += $x * $x
                $sumYh += $r.handles
                $sumXyh += $x * $r.handles
                $sumYw += $r.ws
                $sumXyw += $x * $r.ws
            }
            $den = $n * $sumXX - $sumX * $sumX
            if ([math]::Abs($den) -gt 1e-12) {
                $result.handles_slope_per_hour = [math]::Round(($n * $sumXyh - $sumX * $sumYh) / $den, 3)
                $result.working_set_mb_slope_per_hour = [math]::Round(($n * $sumXyw - $sumX * $sumYw) / $den, 3)
            }
        }
    } elseif ($result.summary_parsed) {
        $result.available = $true
    }
    return $result
}

function Get-SoakCsvSummary {
    param([string]$Path)
    $result = [pscustomobject][ordered]@{
        available = $false
        rows = 0
        elapsed_start_s = $null
        elapsed_end_s = $null
        handles_min = $null
        handles_max = $null
        handles_last = $null
        working_set_mb_min = $null
        working_set_mb_max = $null
        working_set_mb_last = $null
    }
    if (-not $Path -or -not (Test-Path -LiteralPath $Path)) { return $result }
    $rows = @()
    try {
        foreach ($line in (Get-Content -LiteralPath $Path -Encoding UTF8)) {
            if (-not $line -or $line.StartsWith("timestamp,")) { continue }
            $parts = $line.Split(',')
            if ($parts.Length -lt 4) { continue }
            try {
                $rows += [pscustomobject]@{
                    elapsed = [double]$parts[1]
                    handles = [double]$parts[2]
                    ws = [double]$parts[3]
                }
            } catch { }
        }
    } catch {
        return $result
    }
    if ($rows.Count -eq 0) { return $result }
    $result.available = $true
    $result.rows = $rows.Count
    $result.elapsed_start_s = [int]$rows[0].elapsed
    $result.elapsed_end_s = [int]$rows[$rows.Count - 1].elapsed
    $result.handles_min = [int64](($rows | Measure-Object -Property handles -Minimum).Minimum)
    $result.handles_max = [int64](($rows | Measure-Object -Property handles -Maximum).Maximum)
    $result.handles_last = [int64]$rows[$rows.Count - 1].handles
    $result.working_set_mb_min = [double](($rows | Measure-Object -Property ws -Minimum).Minimum)
    $result.working_set_mb_max = [double](($rows | Measure-Object -Property ws -Maximum).Maximum)
    $result.working_set_mb_last = [double]$rows[$rows.Count - 1].ws
    return $result
}

function Get-CadenceSummary {
    param([string]$Path)
    $values = [ordered]@{}
    $lineText = $null
    if ($Path -and (Test-Path -LiteralPath $Path)) {
        try {
            foreach ($line in (Get-Content -LiteralPath $Path -Encoding UTF8)) {
                if ($line -match '^CADENCE-BASELINE\s+(.+)$') {
                    $lineText = $line.Trim()
                    foreach ($m in [regex]::Matches($Matches[1], '([A-Za-z0-9_]+)=([^\s]+)')) {
                        $key = $m.Groups[1].Value
                        $val = $m.Groups[2].Value
                        if ($val -match '^-?\d+$') { $values[$key] = [int64]$val }
                        elseif ($val -match '^-?\d+\.\d+$') { $values[$key] = [double]$val }
                        else { $values[$key] = $val }
                    }
                }
            }
        } catch { }
    }
    return [pscustomobject][ordered]@{
        line = $lineText
        values = $values
    }
}

if (-not $TestExe) {
    $TestExe = Join-Path $RepoRoot "build\bin\Release\soak_test.exe"
}
if (-not (Test-Path $TestExe)) {
    Write-Error ("soak test executable not found: {0}`nBuild it first: cmake --build build --config Release --target soak_test" -f $TestExe)
    exit 1
}

$logDir = Join-Path $RepoRoot "logs"
New-Item -ItemType Directory -Path $logDir -Force | Out-Null
$stamp = Get-Date -Format "yyyyMMdd_HHmmss"
if (-not $ProgressPath) { $ProgressPath = Join-Path $logDir "soak_progress.txt" }
if (-not $ReportPath)   { $ReportPath   = Join-Path $logDir "soak_report_$stamp.txt" }
if ($RecordJsonPath -and -not $CsvPath) {
    # The record keeps the CSV as a wall-clock artifact check; enable one when only a record is asked for.
    $CsvPath = Join-Path $logDir "soak_samples_$stamp.csv"
}

$seconds = [int][math]::Round($Hours * 3600)
if ($seconds -lt 5) { $seconds = 5 }
if ($SampleSeconds -lt 1) { $SampleSeconds = 1 }
if ($PreflightSeconds -lt 0) { $PreflightSeconds = 0 }

$startedAt = (Get-Date).ToString("yyyy-MM-ddTHH:mm:sszzz")
$preflightFindings = New-Object System.Collections.Generic.List[string]
$forbidNames = @()
if ($ForbidProcess) {
    foreach ($rawName in $ForbidProcess.Split(',')) {
        $cleanName = ($rawName.Trim() -replace '\.exe$', '')
        if ($cleanName) { $forbidNames += $cleanName }
    }
}
foreach ($artifact in @(
    @{ Label = "report"; Path = $ReportPath },
    @{ Label = "csv"; Path = $CsvPath },
    @{ Label = "record"; Path = $RecordJsonPath })) {
    if ($artifact.Path -and -not (Remove-StaleArtifact -Path $artifact.Path -Label $artifact.Label)) {
        $preflightFindings.Add(("artifact_cleanup_failed:{0}" -f $artifact.Label)) | Out-Null
    }
}

$forbiddenSeen = @()
$forbiddenProcessCheckError = $null
if ($forbidNames.Count -gt 0) {
    try {
        $runningProcessNames = @(Get-Process -ErrorAction Stop | ForEach-Object { $_.ProcessName })
        foreach ($name in $forbidNames) {
            if ($runningProcessNames -contains $name) {
                $forbiddenSeen += $name
                $preflightFindings.Add(("forbidden_process_running:{0}" -f $name)) | Out-Null
            }
        }
    } catch {
        $forbiddenProcessCheckError = $_.Exception.Message
        $preflightFindings.Add("forbidden_process_check_failed") | Out-Null
        Write-Host ("ERROR: forbidden process check failed: {0}" -f $forbiddenProcessCheckError) -ForegroundColor Red
    }
}

$cpuSamples = @()
$freeMemMb = $null
if ($PreflightSeconds -gt 0) {
    for ($i = 0; $i -lt $PreflightSeconds; $i++) {
        try {
            $loadAvg = (Get-CimInstance Win32_Processor -ErrorAction Stop |
                Measure-Object -Property LoadPercentage -Average).Average
            if ($null -ne $loadAvg) { $cpuSamples += [double]$loadAvg }
        } catch { }
        if ($null -eq $freeMemMb) {
            try {
                $osInfo = Get-CimInstance Win32_OperatingSystem -ErrorAction Stop
                if ($osInfo) { $freeMemMb = [math]::Round([double]$osInfo.FreePhysicalMemory / 1024.0, 1) }
            } catch { }
        }
        if ($i + 1 -lt $PreflightSeconds) { Start-Sleep -Seconds 1 }
    }
}
$cpuAvg = $null
if ($cpuSamples.Count -gt 0) {
    $cpuSum = 0.0
    foreach ($v in $cpuSamples) { $cpuSum += $v }
    $cpuAvg = [math]::Round($cpuSum / $cpuSamples.Count, 1)
}
if ($MaxPreflightCpuPct -gt 0) {
    if ($null -eq $cpuAvg) {
        $preflightFindings.Add("preflight_cpu_sample_unavailable") | Out-Null
    } elseif ($cpuAvg -gt $MaxPreflightCpuPct) {
        $preflightFindings.Add(("preflight_cpu_load_exceeded:avg={0}>max={1}" -f $cpuAvg, $MaxPreflightCpuPct)) | Out-Null
    }
}
$preflightOk = ($preflightFindings.Count -eq 0)

if (-not $preflightOk) {
    Write-Host "========================================" -ForegroundColor Red
    Write-Host "  Soak preflight BLOCKED" -ForegroundColor Red
    foreach ($f in $preflightFindings) { Write-Host ("  finding: {0}" -f $f) -ForegroundColor Red }
    Write-Host "========================================" -ForegroundColor Red
    if ($RecordJsonPath) {
        $blockedRecord = [ordered]@{
            schema = "vfp-soak-window-v1"
            verdict = "BLOCKED"
            findings = @($preflightFindings)
            started_at = $startedAt
            finished_at = (Get-Date).ToString("yyyy-MM-ddTHH:mm:sszzz")
            request = [ordered]@{
                hours = $Hours
                seconds = $seconds
                sample_seconds = $SampleSeconds
                operator_note = $OperatorNote
            }
            preflight = [ordered]@{
                ok = $false
                seconds = $PreflightSeconds
                max_cpu_pct = $MaxPreflightCpuPct
                cpu_load_pct_avg = $cpuAvg
                cpu_samples = @($cpuSamples)
                free_memory_mb_before = $freeMemMb
                forbidden_processes = @($forbidNames)
                forbidden_processes_seen = @($forbiddenSeen)
                forbidden_process_check_error = $forbiddenProcessCheckError
            }
            artifacts = [ordered]@{
                progress = $ProgressPath
                report = $ReportPath
                csv = $(if ($CsvPath) { $CsvPath } else { $null })
                test_log = $null
            }
            test_exit_code = $null
            reading = $null
        }
        if (-not (Write-RecordFile -Path $RecordJsonPath -Record $blockedRecord)) {
            Write-Host "ERROR: blocked record was not written; preflight remains BLOCKED" -ForegroundColor Red
        }
    }
    exit 4
}

Write-Host "========================================" -ForegroundColor Cyan
Write-Host "  Soak run" -ForegroundColor Cyan
Write-Host ("  duration : {0} h ({1} s)" -f $Hours, $seconds)
Write-Host ("  progress : {0}" -f $ProgressPath)
Write-Host ("  report   : {0}" -f $ReportPath)
Write-Host ("  csv      : {0}" -f $(if ($CsvPath) { $CsvPath } else { "(disabled)" }))
Write-Host ("  record   : {0}" -f $(if ($RecordJsonPath) { $RecordJsonPath } else { "(disabled)" }))
Write-Host ("  preflight: cpu_avg={0}% free_mb={1} forbidden_seen={2}" -f $cpuAvg, $freeMemMb, ($forbiddenSeen -join "|"))
Write-Host ("  watch    : Get-Content '{0}' -Wait" -f $ProgressPath)
Write-Host "========================================" -ForegroundColor Cyan

("[{0}] soak start: {1}h" -f (Get-Date -Format 'HH:mm:ss'), $Hours) |
    Out-File -FilePath $ProgressPath -Encoding UTF8 -Append

$env:VFP_SOAK_SECONDS  = "$seconds"
$env:VFP_SOAK_PROGRESS = $ProgressPath
$env:VFP_SOAK_REPORT   = $ReportPath
# QTest default 300000 ms function timeout qFatal()s long runs and exits with
# 0xC0000409 (looks like a crash but it is only the test watchdog). Scale it to
# this run length + 30 min; otherwise the default 72h soak can never finish.
$env:QTEST_FUNCTION_TIMEOUT = [string](($seconds + 1800) * 1000)
# The test binary needs Qt + HALCON + OpenCV DLLs. Point PATH at the deployed folder (which carries all
# of them) exactly like the CMake test environment does - otherwise the process dies with 0xC0000135
# (STATUS_DLL_NOT_FOUND) and the report is never produced (hit for real in the first version).
# The old default "dist\VisionFlowPlatform" is a stale folder name - release packages
# are now "dist\VisionFlowPlatform-rc-*". Pick the newest one that actually carries
# halconcpp.dll; otherwise the soak process dies with 0xC0000135 before any report.
$deployDir = ""
$latest = Get-ChildItem (Join-Path $RepoRoot "dist") -Directory -Filter "VisionFlowPlatform-rc-*" -ErrorAction SilentlyContinue |
    Where-Object { Test-Path (Join-Path $_.FullName "halconcpp.dll") } |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
if ($latest) {
    $deployDir = $latest.FullName
    $env:PATH = $deployDir + ';' + $env:PATH
    $env:QT_PLUGIN_PATH = $deployDir
    Write-Host ("  dlls     : {0}" -f $deployDir)
} else {
    Write-Host "WARNING: no rc-* package with halconcpp.dll found; relying on system PATH" -ForegroundColor Yellow
}
$qtBin = "D:\Qt\6.11.0\msvc2022_64\bin"
if (Test-Path $qtBin) { $env:PATH = $qtBin + ';' + $env:PATH }

$testLog = Join-Path $logDir "soak_test_$stamp.txt"
$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $TestExe
$psi.Arguments = "-o `"$testLog`,txt`""
$psi.WorkingDirectory = $RepoRoot
$psi.UseShellExecute = $false
# Pass it explicitly to the child: $env: only changes the parent, and
# ProcessStartInfo does not reliably inherit it in this host.
$psi.EnvironmentVariables["QTEST_FUNCTION_TIMEOUT"] = [string](($seconds + 1800) * 1000)
# EXEC-19: make the test's duration/progress/report contract explicit for the child
# instead of relying on host-specific environment inheritance.
$psi.EnvironmentVariables["VFP_SOAK_SECONDS"] = "$seconds"
$psi.EnvironmentVariables["VFP_SOAK_PROGRESS"] = $ProgressPath
$psi.EnvironmentVariables["VFP_SOAK_REPORT"] = $ReportPath
if ($env:VFP_SOAK_INTERVAL_MS) {
    $psi.EnvironmentVariables["VFP_SOAK_INTERVAL_MS"] = $env:VFP_SOAK_INTERVAL_MS
}
# OP-070: the soak binary also reads the benchmark phase switches; forward them
# explicitly when the host sets them (same reason as the soak contract above).
foreach ($name in @('VFP_BENCH_SECONDS', 'VFP_BENCH_DB', 'VFP_BENCH_REPORT',
                    'VFP_BENCH_PHASES', 'VFP_BENCH_PHASE_JSON')) {
    $value = [System.Environment]::GetEnvironmentVariable($name)
    if ($value) { $psi.EnvironmentVariables[$name] = $value }
}
$p = [System.Diagnostics.Process]::Start($psi)

$timeoutMs = [int][math]::Min(($seconds + 1800) * 1000, [int]::MaxValue)   # +30 min tail allowance
$sw = [Diagnostics.Stopwatch]::StartNew()
$csvRows = New-Object System.Collections.Generic.List[string]
if ($CsvPath) { $csvRows.Add("timestamp,elapsed_s,handles,working_set_mb") }
$ok = $false
$lastSample = -1
# Poll in 1s slices so we can sample the child process while it runs. The old
# single WaitForExit($timeoutMs) blocked and gave no per-interval leak trend.
while ($sw.Elapsed.TotalMilliseconds -lt $timeoutMs) {
    if ($p.WaitForExit(1000)) { $ok = $true; break }
    if ($CsvPath) {
        $sec = [int]$sw.Elapsed.TotalSeconds
        if ($sec % $SampleSeconds -eq 0 -and $sec -ne $lastSample) {
            $lastSample = $sec
            try {
                $p.Refresh()
                $csvRows.Add(("{0},{1},{2},{3}" -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'),
                    $sec, $p.HandleCount, [math]::Round($p.WorkingSet64 / 1MB, 1)))
            } catch { }
        }
    }
}
$sw.Stop()
$finishedAt = (Get-Date).ToString("yyyy-MM-ddTHH:mm:sszzz")
$findings = New-Object System.Collections.Generic.List[string]
if (-not $ok) {
    try { $p.Kill() } catch { }
    $findings.Add("soak_timeout") | Out-Null
    Write-Host ("soak did not exit within {0} h + 30 min allowance - killed" -f $Hours) -ForegroundColor Red
    $killed = $false
    try { $killed = $p.WaitForExit(5000) } catch { }
    if (-not $killed) {
        $findings.Add("soak_timeout_kill_unconfirmed") | Out-Null
        Write-Host "soak process did not exit within 5 s after Kill()" -ForegroundColor Red
    }
    $exitCode = 2
} else {
    $testExit = $null
    try { $testExit = [int]$p.ExitCode } catch { }
    if ($null -eq $testExit) {
        $findings.Add("test_exit_code_unavailable") | Out-Null
        Write-Host "ERROR: soak test exit code unavailable after exit" -ForegroundColor Red
        $exitCode = 2
    } else {
        $exitCode = $testExit
    }
    Write-Host ("finished: exit code {0}, elapsed {1} min" -f $exitCode, [math]::Round($sw.Elapsed.TotalMinutes, 1))
    if ($exitCode -ne 0) {
        $findings.Add(("test_exit_nonzero:{0}" -f $exitCode)) | Out-Null
    }
}
$finalExitCode = $exitCode

$reportExists = Test-Path -LiteralPath $ReportPath
if ($reportExists) {
    Write-Host "----------------------------------------" -ForegroundColor Cyan
    Get-Content $ReportPath -Encoding UTF8 | Select-Object -First 3 | ForEach-Object { Write-Host $_ }
    # per-node section header in the report is Chinese; match via \u escapes to keep this file ASCII
    # (\u9010\u8282\u70b9 = "per node")
    Get-Content $ReportPath -Encoding UTF8 | Select-String -Pattern '\u9010\u8282\u70B9' -Context 0,20 |
        ForEach-Object { $_.Line; $_.Context.PostContext } | ForEach-Object { Write-Host $_ }
    Write-Host "----------------------------------------" -ForegroundColor Cyan
    Write-Host ("full report: {0}" -f $ReportPath) -ForegroundColor Green
} else {
    # A soak that exits 0 without producing its report has not fulfilled its
    # contract: do not report success on a missing artifact.
    $findings.Add("report_missing") | Out-Null
    Write-Host ("report file not produced: {0}" -f $ReportPath) -ForegroundColor Red
    if ($finalExitCode -eq 0) { $finalExitCode = 3 }
}

$csvWriteFailed = $false
if ($CsvPath) {
    try {
        $csvRows | Out-File -FilePath $CsvPath -Encoding UTF8 -ErrorAction Stop
        Write-Host ("sample CSV: {0} ({1} rows)" -f $CsvPath, ($csvRows.Count - 1)) -ForegroundColor Green
    } catch {
        $csvWriteFailed = $true
        $findings.Add("csv_write_failed") | Out-Null
        Write-Host ("ERROR: failed to write sample CSV {0}: {1}" -f $CsvPath, $_.Exception.Message) -ForegroundColor Red
        try {
            if (Test-Path -LiteralPath $CsvPath -PathType Leaf) {
                Remove-Item -LiteralPath $CsvPath -Force -ErrorAction Stop
            }
        } catch { }
    }
}

# Parse artifacts and build the machine-readable window record.
# The report per-second samples use the test clock (same clock as warmup/deltas);
# CSV stays a wall-clock process artifact check and is not used for verdict thresholds.
$warmupFallbackSec = [math]::Min(5, [math]::Max(1, [int][math]::Floor($seconds / 4)))
$reportReading = Get-SoakReportReading -Path $ReportPath -FallbackWarmupSec $warmupFallbackSec
$csvSummary = Get-SoakCsvSummary -Path $CsvPath
$cadence = Get-CadenceSummary -Path $ReportPath

if ($reportExists) {
    if (-not $reportReading.summary_parsed) {
        $findings.Add("report_summary_unparsed") | Out-Null
    }
    if ($reportReading.samples_total -lt 2) {
        $findings.Add("report_samples_insufficient") | Out-Null
    }
    if (-not $cadence.line) {
        $findings.Add("cadence_baseline_missing") | Out-Null
    }
    $cadenceValues = $cadence.values
    if ($cadence.line -and -not $cadenceValues.Contains("rounds")) {
        $findings.Add("cadence_rounds_missing") | Out-Null
    } elseif ($cadence.line -and $null -ne $reportReading.rounds -and
              ([int64]$cadenceValues["rounds"] -ne [int64]$reportReading.rounds)) {
        $findings.Add("rounds_mismatch") | Out-Null
    }
    if ($null -ne $reportReading.failed_rounds -and $reportReading.failed_rounds -gt 0) {
        $findings.Add(("failed_rounds_nonzero:{0}" -f $reportReading.failed_rounds)) | Out-Null
    }
    if ($null -ne $reportReading.handles_delta -and $reportReading.handles_delta -gt 500) {
        $findings.Add(("handle_growth_exceeds_contract:{0}>500" -f $reportReading.handles_delta)) | Out-Null
    }
    if ($null -ne $reportReading.working_set_mb_delta -and $reportReading.working_set_mb_delta -gt 300) {
        $findings.Add(("working_set_growth_exceeds_contract:{0}>300" -f $reportReading.working_set_mb_delta)) | Out-Null
    }
}
if ($CsvPath -and -not $csvSummary.available -and -not $csvWriteFailed) {
    $findings.Add("csv_unavailable") | Out-Null
}

$verdict = "PASS"
if ($findings.Count -gt 0) { $verdict = "FAIL" }

$recordWriteFailed = $false
if ($RecordJsonPath) {
    $record = [ordered]@{
        schema = "vfp-soak-window-v1"
        verdict = $verdict
        findings = @($findings)
        started_at = $startedAt
        finished_at = $finishedAt
        request = [ordered]@{
            hours = $Hours
            seconds = $seconds
            sample_seconds = $SampleSeconds
            operator_note = $OperatorNote
        }
        preflight = [ordered]@{
            ok = $true
            seconds = $PreflightSeconds
            max_cpu_pct = $MaxPreflightCpuPct
            cpu_load_pct_avg = $cpuAvg
            cpu_samples = @($cpuSamples)
            free_memory_mb_before = $freeMemMb
            forbidden_processes = @($forbidNames)
            forbidden_processes_seen = @($forbiddenSeen)
            forbidden_process_check_error = $forbiddenProcessCheckError
        }
        artifacts = [ordered]@{
            progress = $ProgressPath
            report = $ReportPath
            csv = $(if ($CsvPath) { $CsvPath } else { $null })
            test_log = $testLog
        }
        test_exit_code = $exitCode
        reading = [ordered]@{
            cadence = $cadence
            report_reading = $reportReading
            csv_summary = $csvSummary
        }
    }
    if (-not (Write-RecordFile -Path $RecordJsonPath -Record $record)) {
        $recordWriteFailed = $true
        $findings.Add("record_write_failed") | Out-Null
        $verdict = "FAIL"
        if ($finalExitCode -eq 0) { $finalExitCode = 5 }
    }
}

if ($verdict -eq "FAIL" -and $finalExitCode -eq 0) {
    $finalExitCode = 1
}

foreach ($f in $findings) {
    Write-Host ("finding : {0}" -f $f) -ForegroundColor Red
}
Write-Host ("verdict : {0} findings={1}" -f $verdict, $findings.Count) -ForegroundColor $(if ($verdict -eq "PASS") { "Green" } else { "Red" })
if ($RecordJsonPath -and -not $recordWriteFailed) {
    Write-Host ("record verdict: {0} findings={1}" -f $verdict, $findings.Count) -ForegroundColor $(if ($verdict -eq "PASS") { "Green" } else { "Red" })
}

exit $finalExitCode

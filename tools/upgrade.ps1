# ============================================================
# VisionFlowPlatform 升级与回退脚本 (Windows / PowerShell)
# ------------------------------------------------------------
# 为什么要有这个脚本：WS-15 要求目标机能完成“升级、回退”，但此前只有 tools\deploy.ps1
# 生成部署包，没有任何升级/回退工具——现场升级只能手工覆盖文件，出问题没有可回退的备份。
#
# 做法：
#   1. 升级前把安装目录里的程序文件（不含 data/logs/schemes 用户数据）备份到
#      <InstallDir>.backups\<时间>-<旧exe哈希前8位>，并写 backup-manifest.json（逐文件 SHA256）；
#   2. 把新部署包里的文件覆盖进安装目录，永不覆盖 data/logs/schemes；
#   3. 升级后核对新 exe 哈希与部署包一致；
#   4. 任何一步失败自动用本次备份回退，退出码 2；
#   5. -Rollback 按最近一次备份（或 -BackupDir 指定）恢复程序文件：先校验备份文件哈希，
#      备份损坏则拒绝回退且不改动安装目录；回退时删除新版本新增、旧版本没有的程序文件，
#      用户数据目录始终不动。
#
# 用法（在仓库根目录或任意目录执行）：
#   powershell -ExecutionPolicy Bypass -File tools\upgrade.ps1 -InstallDir C:\VisionFlowPlatform -PackageDir D:\pkg\VisionFlowPlatform
#   powershell -ExecutionPolicy Bypass -File tools\upgrade.ps1 -InstallDir C:\VisionFlowPlatform -Rollback
#   powershell -ExecutionPolicy Bypass -File tools\upgrade.ps1 -InstallDir C:\VisionFlowPlatform -ListBackups
#   powershell -ExecutionPolicy Bypass -File tools\upgrade.ps1 -SelfTest
#
# 退出码：0 成功；1 参数/环境错误（未改动安装目录）；2 升级失败（已自动回退）；
#         3 回退失败（安装目录保持回退前状态）；4 自测失败
# ============================================================

param(
    [string]$InstallDir = "",
    [string]$PackageDir = "",
    [string]$BackupRoot = "",
    [switch]$Rollback,
    [string]$BackupDir = "",
    [switch]$ListBackups,
    [switch]$SelfTest
)

$ErrorActionPreference = "Stop"

$script:UserDataDirs = @("data", "logs", "schemes")
$script:ManifestSchema = "vfp-upgrade-backup-v1"

function Write-Info([string]$msg) { Write-Host ("  " + $msg) }
function Write-Step([string]$msg) { Write-Host ""; Write-Host ("=== " + $msg + " ===") -ForegroundColor Cyan }

function Get-Sha256([string]$path) {
    return (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Get-RelativePath([string]$root, [string]$full) {
    $r = $root.TrimEnd('\', '/')
    if ($full.Length -le $r.Length) { return "" }
    return $full.Substring($r.Length).TrimStart('\', '/')
}

function Test-IsUserData([string]$rel) {
    $first = ($rel -split '[\\/]')[0].ToLowerInvariant()
    return ($script:UserDataDirs -contains $first)
}

function Get-ProgramFiles([string]$dir) {
    $root = (Resolve-Path -LiteralPath $dir).Path
    $out = @()
    foreach ($f in (Get-ChildItem -LiteralPath $root -Recurse -File -Force)) {
        $rel = Get-RelativePath $root $f.FullName
        if ($rel -eq "") { continue }
        if (Test-IsUserData $rel) { continue }
        $out += [pscustomobject]@{ Rel = $rel; Full = $f.FullName; Length = $f.Length }
    }
    return $out
}

function Get-DefaultBackupRoot([string]$installRoot) {
    return ($installRoot.TrimEnd('\', '/') + ".backups")
}

function New-Backup([string]$installRoot, [string]$backupRoot) {
    $exe = Join-Path $installRoot "VisionFlowPlatform.exe"
    $oldHash = Get-Sha256 $exe
    $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
    $name = $stamp + "-" + $oldHash.Substring(0, 8)
    $dir = Join-Path $backupRoot $name
    if (Test-Path -LiteralPath $dir) { $dir = $dir + "-" + (Get-Random -Minimum 1000 -Maximum 9999) }
    New-Item -ItemType Directory -Path $dir -Force | Out-Null
    $files = @()
    foreach ($f in (Get-ProgramFiles $installRoot)) {
        $dst = Join-Path $dir $f.Rel
        $dstParent = Split-Path -Parent $dst
        if (-not (Test-Path -LiteralPath $dstParent)) { New-Item -ItemType Directory -Path $dstParent -Force | Out-Null }
        Copy-Item -LiteralPath $f.Full -Destination $dst -Force
        $files += [pscustomobject]@{ path = $f.Rel; sha256 = (Get-Sha256 $dst); size = $f.Length }
    }
    $manifest = [pscustomobject]@{
        schema = $script:ManifestSchema
        createdAt = (Get-Date).ToString("o")
        installDir = $installRoot
        oldExeSha256 = $oldHash
        files = $files
    }
    $manifestPath = Join-Path $dir "backup-manifest.json"
    $json = $manifest | ConvertTo-Json -Depth 6
    [System.IO.File]::WriteAllText($manifestPath, $json, (New-Object System.Text.UTF8Encoding($false)))
    return [pscustomobject]@{ Dir = $dir; Manifest = $manifest; ManifestPath = $manifestPath }
}

function Read-Manifest([string]$dir) {
    $path = Join-Path $dir "backup-manifest.json"
    if (-not (Test-Path -LiteralPath $path)) { throw "备份缺少 backup-manifest.json: $dir" }
    $m = Get-Content -LiteralPath $path -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($m.schema -ne $script:ManifestSchema) { throw ("备份清单版本不认识: " + $m.schema) }
    return $m
}

function Test-BackupIntegrity([string]$dir, $manifest) {
    foreach ($f in $manifest.files) {
        $p = Join-Path $dir $f.path
        if (-not (Test-Path -LiteralPath $p)) { throw ("备份文件缺失: " + $f.path) }
        $h = Get-Sha256 $p
        if ($h -ne $f.sha256) { throw ("备份文件哈希不符（备份已损坏或被改动）: " + $f.path) }
    }
}

function Restore-Backup([string]$installRoot, [string]$backupDir) {
    $manifest = Read-Manifest $backupDir
    Test-BackupIntegrity $backupDir $manifest
    $keep = @{}
    foreach ($f in $manifest.files) { $keep[$f.path.ToLowerInvariant()] = $true }
    # 删除新版本新增、旧版本没有的程序文件（用户数据目录不动）
    foreach ($f in (Get-ProgramFiles $installRoot)) {
        if (-not $keep.ContainsKey($f.Rel.ToLowerInvariant())) {
            Remove-Item -LiteralPath $f.Full -Force
        }
    }
    # 拷回旧版本程序文件
    foreach ($f in $manifest.files) {
        $src = Join-Path $backupDir $f.path
        $dst = Join-Path $installRoot $f.path
        $dstParent = Split-Path -Parent $dst
        if (-not (Test-Path -LiteralPath $dstParent)) { New-Item -ItemType Directory -Path $dstParent -Force | Out-Null }
        Copy-Item -LiteralPath $src -Destination $dst -Force
    }
    $exe = Join-Path $installRoot "VisionFlowPlatform.exe"
    if (-not (Test-Path -LiteralPath $exe)) { throw "回退后找不到 VisionFlowPlatform.exe" }
    $h = Get-Sha256 $exe
    if ($h -ne $manifest.oldExeSha256) { throw "回退后 exe 哈希与备份清单不一致" }
    return $manifest
}

function Append-UpgradeLog([string]$installRoot, [string]$line) {
    $logs = Join-Path $installRoot "logs"
    if (-not (Test-Path -LiteralPath $logs)) { New-Item -ItemType Directory -Path $logs -Force | Out-Null }
    $logPath = Join-Path $logs "upgrade.log"
    $stamp = (Get-Date).ToString("yyyy-MM-dd HH:mm:ss")
    [System.IO.File]::AppendAllText($logPath, ($stamp + " " + $line + "`r`n"), (New-Object System.Text.UTF8Encoding($false)))
}

function Invoke-Upgrade([string]$installDir, [string]$packageDir, [string]$backupRoot) {
    if (-not (Test-Path -LiteralPath $installDir)) { throw "安装目录不存在: $installDir" }
    $installRoot = (Resolve-Path -LiteralPath $installDir).Path
    if (-not (Test-Path -LiteralPath $packageDir)) { throw "部署包目录不存在: $packageDir" }
    $packageRoot = (Resolve-Path -LiteralPath $packageDir).Path
    $installExe = Join-Path $installRoot "VisionFlowPlatform.exe"
    $packageExe = Join-Path $packageRoot "VisionFlowPlatform.exe"
    if (-not (Test-Path -LiteralPath $installExe)) { throw "安装目录里没有 VisionFlowPlatform.exe: $installRoot" }
    if (-not (Test-Path -LiteralPath $packageExe)) { throw "部署包里没有 VisionFlowPlatform.exe: $packageRoot" }
    if ($installRoot.ToLowerInvariant() -eq $packageRoot.ToLowerInvariant()) { throw "安装目录与部署包目录不能是同一个目录" }
    if (-not $backupRoot) { $backupRoot = Get-DefaultBackupRoot $installRoot }
    if (-not (Test-Path -LiteralPath $backupRoot)) { New-Item -ItemType Directory -Path $backupRoot -Force | Out-Null }
    $backupRoot = (Resolve-Path -LiteralPath $backupRoot).Path

    $oldHash = Get-Sha256 $installExe
    $newHash = Get-Sha256 $packageExe
    Write-Step "备份当前版本"
    $backup = New-Backup $installRoot $backupRoot
    Write-Info ("备份目录: " + $backup.Dir)
    Write-Info ("旧 exe SHA256: " + $oldHash)
    Write-Info ("新 exe SHA256: " + $newHash)

    try {
        Write-Step "覆盖程序文件（不覆盖 data/logs/schemes）"
        $copied = 0
        foreach ($f in (Get-ChildItem -LiteralPath $packageRoot -Recurse -File -Force)) {
            $rel = Get-RelativePath $packageRoot $f.FullName
            if ($rel -eq "") { continue }
            if (Test-IsUserData $rel) { continue }
            $dst = Join-Path $installRoot $rel
            $dstParent = Split-Path -Parent $dst
            if (-not (Test-Path -LiteralPath $dstParent)) { New-Item -ItemType Directory -Path $dstParent -Force | Out-Null }
            Copy-Item -LiteralPath $f.FullName -Destination $dst -Force
            $copied++
        }
        Write-Info ("已覆盖 " + $copied + " 个文件")

        Write-Step "核对升级结果"
        $installedHash = Get-Sha256 $installExe
        if ($installedHash -ne $newHash) { throw "升级后 exe 哈希与部署包不一致" }
        Write-Info "新 exe 哈希与部署包一致"
        Append-UpgradeLog $installRoot ("upgrade OK old=" + $oldHash + " new=" + $newHash + " backup=" + $backup.Dir)
        return $backup.Dir
    } catch {
        $reason = $_.Exception.Message
        Write-Host ("升级失败: " + $reason) -ForegroundColor Red
        Write-Step "自动回退到升级前版本"
        try {
            Restore-Backup $installRoot $backup.Dir | Out-Null
            Append-UpgradeLog $installRoot ("upgrade FAILED and rolled back: " + $reason + " backup=" + $backup.Dir)
            Write-Info "已自动回退"
        } catch {
            Write-Host ("自动回退也失败: " + $_.Exception.Message) -ForegroundColor Red
            throw ("升级失败且自动回退失败: " + $reason + " / " + $_.Exception.Message)
        }
        throw ("升级失败（已自动回退）: " + $reason)
    }
}

function Get-LatestBackup([string]$backupRoot) {
    if (-not (Test-Path -LiteralPath $backupRoot)) { return $null }
    $dirs = @(Get-ChildItem -LiteralPath $backupRoot -Directory |
        Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName "backup-manifest.json") } |
        Sort-Object Name -Descending)
    if ($dirs.Count -eq 0) { return $null }
    return $dirs[0].FullName
}

function Invoke-SelfTest() {
    $failed = 0
    $cases = 0
    $root = Join-Path ([System.IO.Path]::GetTempPath()) ("vfp-upgrade-selftest-" + [guid]::NewGuid().ToString("N"))
    function Check([string]$name, [bool]$ok) {
        $script:selftestCases++
        if ($ok) { Write-Host ("  [PASS] " + $name) -ForegroundColor Green }
        else { $script:selftestFailed++; Write-Host ("  [FAIL] " + $name) -ForegroundColor Red }
    }
    $script:selftestCases = 0
    $script:selftestFailed = 0
    try {
        $install = Join-Path $root "install"
        $package = Join-Path $root "package"
        $packageBad = Join-Path $root "package-bad"
        $backupRoot = Join-Path $root "backups"
        foreach ($d in @($install, (Join-Path $install "data"), (Join-Path $install "schemes"), (Join-Path $install "logs"), $package, (Join-Path $package "data"), $packageBad)) {
            New-Item -ItemType Directory -Path $d -Force | Out-Null
        }
        $utf8 = New-Object System.Text.UTF8Encoding($false)
        [System.IO.File]::WriteAllText((Join-Path $install "VisionFlowPlatform.exe"), "old-exe-v1", $utf8)
        [System.IO.File]::WriteAllText((Join-Path $install "Qt6Core.dll"), "qt-old", $utf8)
        [System.IO.File]::WriteAllText((Join-Path $install "data\visionflow.db"), "db-data", $utf8)
        [System.IO.File]::WriteAllText((Join-Path $install "schemes\demo.vfp"), "scheme-data", $utf8)
        [System.IO.File]::WriteAllText((Join-Path $install "logs\crash.log"), "log-data", $utf8)
        [System.IO.File]::WriteAllText((Join-Path $package "VisionFlowPlatform.exe"), "new-exe-v2", $utf8)
        [System.IO.File]::WriteAllText((Join-Path $package "Qt6Core.dll"), "qt-new", $utf8)
        [System.IO.File]::WriteAllText((Join-Path $package "newlib.dll"), "new-lib", $utf8)
        [System.IO.File]::WriteAllText((Join-Path $package "data\should-not-overwrite.txt"), "pkg-data", $utf8)
        [System.IO.File]::WriteAllText((Join-Path $packageBad "readme.txt"), "no-exe", $utf8)

        $oldHash = Get-Sha256 (Join-Path $install "VisionFlowPlatform.exe")
        $newHash = Get-Sha256 (Join-Path $package "VisionFlowPlatform.exe")

        Write-Step "自测 1：升级（备份 + 覆盖程序文件 + 保留用户数据）"
        $backupDir = Invoke-Upgrade $install $package $backupRoot
        Check "升级后 exe 为新版本" ((Get-Content -LiteralPath (Join-Path $install "VisionFlowPlatform.exe") -Raw) -eq "new-exe-v2")
        Check "升级后 Qt6Core.dll 为新版本" ((Get-Content -LiteralPath (Join-Path $install "Qt6Core.dll") -Raw) -eq "qt-new")
        Check "新版本新增文件已安装" (Test-Path -LiteralPath (Join-Path $install "newlib.dll"))
        Check "数据库文件未被覆盖" ((Get-Content -LiteralPath (Join-Path $install "data\visionflow.db") -Raw) -eq "db-data")
        Check "方案文件未被覆盖" ((Get-Content -LiteralPath (Join-Path $install "schemes\demo.vfp") -Raw) -eq "scheme-data")
        Check "日志文件未被覆盖" ((Get-Content -LiteralPath (Join-Path $install "logs\crash.log") -Raw) -eq "log-data")
        Check "部署包里的 data 不写入安装目录" (-not (Test-Path -LiteralPath (Join-Path $install "data\should-not-overwrite.txt")))
        $manifest = Read-Manifest $backupDir
        Check "备份清单记录旧 exe 哈希" ($manifest.oldExeSha256 -eq $oldHash)
        Check "升级日志已追加" ((Get-Content -LiteralPath (Join-Path $install "logs\upgrade.log") -Raw) -match "upgrade OK")

        Write-Step "自测 2：回退（恢复旧程序文件 + 删除新版本新增文件 + 保留用户数据）"
        Restore-Backup $install $backupDir | Out-Null
        Check "回退后 exe 为旧版本" ((Get-Content -LiteralPath (Join-Path $install "VisionFlowPlatform.exe") -Raw) -eq "old-exe-v1")
        Check "回退后 Qt6Core.dll 为旧版本" ((Get-Content -LiteralPath (Join-Path $install "Qt6Core.dll") -Raw) -eq "qt-old")
        Check "回退后新版本新增文件已删除" (-not (Test-Path -LiteralPath (Join-Path $install "newlib.dll")))
        Check "回退后数据库文件仍在" ((Get-Content -LiteralPath (Join-Path $install "data\visionflow.db") -Raw) -eq "db-data")
        Check "回退后方案文件仍在" ((Get-Content -LiteralPath (Join-Path $install "schemes\demo.vfp") -Raw) -eq "scheme-data")
        Check "回退后日志文件仍在" ((Get-Content -LiteralPath (Join-Path $install "logs\crash.log") -Raw) -eq "log-data")

        Write-Step "自测 3：部署包缺 exe 时拒绝升级且不改动安装目录"
        $backupCountBefore = @(Get-ChildItem -LiteralPath $backupRoot -Directory).Count
        $refused = $false
        try { Invoke-Upgrade $install $packageBad $backupRoot | Out-Null } catch { $refused = $true }
        Check "缺 exe 的部署包被拒绝" $refused
        Check "拒绝后 exe 仍为旧版本" ((Get-Content -LiteralPath (Join-Path $install "VisionFlowPlatform.exe") -Raw) -eq "old-exe-v1")
        Check "拒绝后不产生新备份" (@(Get-ChildItem -LiteralPath $backupRoot -Directory).Count -eq $backupCountBefore)

        Write-Step "自测 4：备份损坏时拒绝回退且不改动安装目录"
        $backupDir2 = Invoke-Upgrade $install $package $backupRoot
        [System.IO.File]::WriteAllText((Join-Path $backupDir2 "Qt6Core.dll"), "tampered", $utf8)
        $rollbackRefused = $false
        try { Restore-Backup $install $backupDir2 | Out-Null } catch { $rollbackRefused = $true }
        Check "备份损坏时回退被拒绝" $rollbackRefused
        Check "拒绝回退后 exe 仍为新版本" ((Get-Content -LiteralPath (Join-Path $install "VisionFlowPlatform.exe") -Raw) -eq "new-exe-v2")
        Check "拒绝回退后 Qt6Core.dll 未被改动" ((Get-Content -LiteralPath (Join-Path $install "Qt6Core.dll") -Raw) -eq "qt-new")
        Check "最新备份可被找到" ((Get-LatestBackup $backupRoot) -eq $backupDir2)
    } catch {
        $script:selftestFailed++
        Write-Host ("  [FAIL] 自测异常: " + $_.Exception.Message) -ForegroundColor Red
    } finally {
        if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue }
    }
    Write-Host ("[SELFTEST] cases=" + $script:selftestCases + " failed=" + $script:selftestFailed)
    if ($script:selftestFailed -eq 0 -and $script:selftestCases -gt 0) {
        Write-Host "[SELFTEST] PASS" -ForegroundColor Green
        return 0
    }
    Write-Host "[SELFTEST] FAIL" -ForegroundColor Red
    return 4
}

if ($SelfTest) {
    exit (Invoke-SelfTest)
}

if (-not $InstallDir) {
    Write-Host "缺少 -InstallDir（或使用 -SelfTest）" -ForegroundColor Red
    exit 1
}
if (-not (Test-Path -LiteralPath $InstallDir)) {
    Write-Host ("安装目录不存在: " + $InstallDir) -ForegroundColor Red
    exit 1
}
$installRoot = (Resolve-Path -LiteralPath $InstallDir).Path
$backupRootResolved = if ($BackupRoot) { $BackupRoot } else { Get-DefaultBackupRoot $installRoot }

if ($ListBackups) {
    if (-not (Test-Path -LiteralPath $backupRootResolved)) {
        Write-Host ("没有备份目录: " + $backupRootResolved)
        exit 0
    }
    $dirs = @(Get-ChildItem -LiteralPath $backupRootResolved -Directory |
        Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName "backup-manifest.json") } |
        Sort-Object Name -Descending)
    if ($dirs.Count -eq 0) { Write-Host "没有可用备份" }
    foreach ($d in $dirs) {
        $m = Read-Manifest $d.FullName
        Write-Host ($d.Name + "  oldExe=" + $m.oldExeSha256.Substring(0, 12) + "  files=" + @($m.files).Count + "  " + $d.FullName)
    }
    exit 0
}

if ($Rollback) {
    try {
        $dir = if ($BackupDir) { $BackupDir } else { Get-LatestBackup $backupRootResolved }
        if (-not $dir) {
            Write-Host ("没有可用备份: " + $backupRootResolved) -ForegroundColor Red
            exit 1
        }
        Write-Step "回退到备份"
        Write-Info ("备份目录: " + $dir)
        $manifest = Restore-Backup $installRoot $dir
        Append-UpgradeLog $installRoot ("rollback OK to=" + $manifest.oldExeSha256 + " backup=" + $dir)
        Write-Host ("回退完成: " + $dir) -ForegroundColor Green
        exit 0
    } catch {
        Write-Host ("回退失败: " + $_.Exception.Message) -ForegroundColor Red
        exit 3
    }
}

if (-not $PackageDir) {
    Write-Host "缺少 -PackageDir（或使用 -Rollback / -ListBackups / -SelfTest）" -ForegroundColor Red
    exit 1
}
if (-not (Test-Path -LiteralPath $PackageDir)) {
    Write-Host ("部署包目录不存在: " + $PackageDir) -ForegroundColor Red
    exit 1
}
$packageRoot = (Resolve-Path -LiteralPath $PackageDir).Path
if (-not (Test-Path -LiteralPath (Join-Path $installRoot "VisionFlowPlatform.exe"))) {
    Write-Host ("安装目录里没有 VisionFlowPlatform.exe: " + $installRoot) -ForegroundColor Red
    exit 1
}
if (-not (Test-Path -LiteralPath (Join-Path $packageRoot "VisionFlowPlatform.exe"))) {
    Write-Host ("部署包里没有 VisionFlowPlatform.exe: " + $packageRoot) -ForegroundColor Red
    exit 1
}
try {
    $b = Invoke-Upgrade $installRoot $packageRoot $backupRootResolved
    Write-Host ("升级完成，备份在: " + $b) -ForegroundColor Green
    exit 0
} catch {
    Write-Host ($_.Exception.Message) -ForegroundColor Red
    exit 2
}

# GSEngine 世界流送「穿越走查」脚本（M16.6 流送验收靶）
#
# 用法（仓库根）：
#   powershell -ExecutionPolicy Bypass -File tools\worldwalk.ps1
#   powershell -ExecutionPolicy Bypass -File tools\worldwalk.ps1 -Backends opengl,vulkan -Seconds 60
#   powershell -ExecutionPolicy Bypass -File tools\worldwalk.ps1 -OutDir log\shots_world -Interval 5
#
# 默认对 world_demo（8×8 cell 地形世界）跑 Release 编辑器的 --worldwalk：
#   预热（锚点等流送收敛 + 30 帧稳定）→ 真实时钟匀速穿越 → 逐帧统计帧间隔、按间隔截图（可选）
# 解析日志中的「WORLDWALK 预热完成 / WORLDWALK 完成」行并校验：
#   超50ms=0、IO 失败=0、挂载失败=0、末态 mounted>0、帧数>0、全程 0 ERROR / 0 条慢帧 WARN，
#   且实际时长不短于请求秒数。任一不满足返回 1。
#
# 这是 M17 地形系统 T4（接入流送）的回归基准：地形改造后先跑本脚本 + rendercheck 世界项。

param(
    [string]$Exe = "x64\Release\GSEngineEditor.exe",
    [string]$World = "worlds/world_demo/world_demo.world",
    [string[]]$Backends = @("opengl"),
    [double]$Seconds = 60,
    [double]$Interval = 5,
    [string]$OutDir = "",        # 空 = 不写 BMP（仅日志记哈希）；给定则写 walk_001.bmp...
    [string]$Size = "1280x720",
    [int]$TimeoutSec = 0         # 0 = 自动（Seconds + 120 s）
)

$ErrorActionPreference = "Stop"
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }

$Root = Split-Path -Parent $PSScriptRoot
$ExePath = Join-Path $Root $Exe
if (-not (Test-Path -LiteralPath $ExePath)) {
    Write-Host "未找到编辑器可执行文件: $ExePath"
    exit 2
}
if ($TimeoutSec -le 0) { $TimeoutSec = [int]($Seconds + 120) }

$Results = @()
$Failed = $false

# 参数含空白时加引号（ProcessStartInfo.Arguments 是单字符串）
function Quote-Arg([string]$Value) {
    if ($Value -match '[\s"]') { return '"' + ($Value -replace '"', '\"') + '"' }
    return $Value
}

foreach ($Backend in $Backends) {
    $ArgList = @(
        "--api=$Backend",
        "--world=$World",
        "--worldwalk=$Seconds",
        "--walk-interval=$Interval",
        "--size=$Size"
    )
    if (-not [string]::IsNullOrWhiteSpace($OutDir)) {
        $ArgList += "--walk-out=$OutDir"
    }
    $Label = "{0} {1}" -f $World, $Backend

    # 用 ProcessStartInfo 直接起进程：Start-Process -PassThru 在 Windows PowerShell 5.1
    # 读不到已退出进程的 ExitCode；异步读 stdout/stderr 防止管道缓冲写满卡死。
    $Psi = New-Object System.Diagnostics.ProcessStartInfo
    $Psi.FileName = $ExePath
    $Psi.Arguments = (($ArgList | ForEach-Object { Quote-Arg $_ }) -join " ")
    $Psi.WorkingDirectory = $Root
    $Psi.UseShellExecute = $false
    $Psi.RedirectStandardOutput = $true
    $Psi.RedirectStandardError = $true
    $Psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $Psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8
    $Proc = [System.Diagnostics.Process]::Start($Psi)
    $OutTask = $Proc.StandardOutput.ReadToEndAsync()
    $ErrTask = $Proc.StandardError.ReadToEndAsync()
    $Exited = $Proc.WaitForExit($TimeoutSec * 1000)
    if (-not $Exited) {
        try { $Proc.Kill() } catch { }
        Write-Host ("[FAIL] {0}: 超时 {1}s" -f $Label, $TimeoutSec)
        $Failed = $true
        continue
    }
    $Proc.WaitForExit()

    $Text = $OutTask.Result
    if ($ErrTask.Result.Length -gt 0) { $Text += "`n" + $ErrTask.Result }
    $ExitCode = $Proc.ExitCode

    $Warm = [regex]::Match($Text,
        "WORLDWALK 预热完成（(\d+) 帧，已挂载 (\d+) cell / (\d+) 实体）")
    $Done = [regex]::Match($Text,
        "WORLDWALK 完成: 时长=([\d.]+)s 帧=(\d+) 平均=([\d.]+)ms 最大=([\d.]+)ms 超50ms=(\d+) 截图=(\d+) \| 末态 cell mounted=(\d+) 卸载累计=(\d+) IO 失败=(\d+) 挂载失败=(\d+)")
    $ErrorLines = [regex]::Matches($Text, "(?m)^.*\[ERROR\].*$")
    $SlowLines = [regex]::Matches($Text, "(?m)^.*WORLDWALK 慢帧.*$")

    $Reasons = @()
    if ($ExitCode -ne 0) { $Reasons += "退出码 $ExitCode" }
    if (-not $Warm.Success) { $Reasons += "缺少「WORLDWALK 预热完成」行" }
    if (-not $Done.Success) { $Reasons += "缺少「WORLDWALK 完成」行" }
    if ($ErrorLines.Count -gt 0) { $Reasons += ("ERROR {0} 条" -f $ErrorLines.Count) }

    if ($Done.Success) {
        $Dur = [double]$Done.Groups[1].Value
        $Frames = [int]$Done.Groups[2].Value
        $AvgMs = [double]$Done.Groups[3].Value
        $MaxMs = [double]$Done.Groups[4].Value
        $Over50 = [int]$Done.Groups[5].Value
        $Shots = [int]$Done.Groups[6].Value
        $Mounted = [int]$Done.Groups[7].Value
        $Unloaded = [int]$Done.Groups[8].Value
        $IoFail = [int]$Done.Groups[9].Value
        $MountFail = [int]$Done.Groups[10].Value
        if ($Over50 -ne 0) { $Reasons += "超50ms=$Over50" }
        if ($IoFail -ne 0) { $Reasons += "IO 失败=$IoFail" }
        if ($MountFail -ne 0) { $Reasons += "挂载失败=$MountFail" }
        if ($Mounted -le 0) { $Reasons += "末态 mounted=0" }
        if ($Frames -le 0) { $Reasons += "帧数=0" }
        if ($Dur + 0.05 -lt $Seconds) { $Reasons += ("时长 {0:F2}s < 请求 {1:F1}s" -f $Dur, $Seconds) }
        if ($SlowLines.Count -gt 0) { $Reasons += "慢帧 WARN $($SlowLines.Count) 条" }
        if ($Shots -le 0) { $Reasons += "截图为 0" }

        $WarmFrames = if ($Warm.Success) { $Warm.Groups[1].Value } else { "?" }
        $WarmMounted = if ($Warm.Success) { $Warm.Groups[2].Value } else { "?" }
        $WarmEntities = if ($Warm.Success) { $Warm.Groups[3].Value } else { "?" }
        $Row = [pscustomobject]@{
            Backend   = $Backend
            Duration  = $Dur
            Frames    = $Frames
            AvgMs     = $AvgMs
            MaxMs     = $MaxMs
            Over50    = $Over50
            Shots     = $Shots
            Mounted   = $Mounted
            Unloaded  = $Unloaded
            IoFail    = $IoFail
            MountFail = $MountFail
            Warm      = "$WarmFrames 帧 / $WarmMounted cell / $WarmEntities 实体"
            Ok        = ($Reasons.Count -eq 0)
        }
        $Results += $Row
        $Tag = if ($Row.Ok) { "[ OK ]" } else { "[FAIL]" }
        Write-Host ("{0} {1} {2}: 时长={3:F2}s 帧={4} 平均={5:F2}ms 最大={6:F2}ms 超50ms={7} 截图={8} | 末态 mounted={9} 卸载累计={10} IO失败={11} 挂载失败={12} | 预热 {13}" -f `
            $Tag, $World, $Backend, $Dur, $Frames, $AvgMs, $MaxMs, $Over50, $Shots, `
            $Mounted, $Unloaded, $IoFail, $MountFail, $Row.Warm)
        if ($Reasons.Count -gt 0) {
            Write-Host ("       原因: " + ($Reasons -join "；"))
            $Failed = $true
            foreach ($Line in $ErrorLines | Select-Object -First 5) {
                Write-Host ("       " + $Line.Value.Trim())
            }
        }
    } else {
        $Failed = $true
        Write-Host ("[FAIL] {0}: {1}（exit={2}）" -f $Label, ($Reasons -join "；"), $ExitCode)
        if ($Text.Length -gt 0) {
            $Tail = ($Text -split "`r?`n") | Select-Object -Last 8
            foreach ($Line in $Tail) { if ($Line.Trim().Length -gt 0) { Write-Host ("       " + $Line.Trim()) } }
        }
    }
}

Write-Host ""
Write-Host "==== worldwalk 汇总 ===="
foreach ($R in $Results) {
    $Tag = if ($R.Ok) { "[ OK ]" } else { "[FAIL]" }
    Write-Host ("{0} {1,-7} 时长={2,6:F2}s 帧={3,5} 平均={4,5:F2}ms 最大={5,6:F2}ms 超50ms={6} 截图={7,2} mounted={8} 卸载={9} IO失败={10} 挂载失败={11}" -f `
        $Tag, $R.Backend, $R.Duration, $R.Frames, $R.AvgMs, $R.MaxMs, $R.Over50, $R.Shots, `
        $R.Mounted, $R.Unloaded, $R.IoFail, $R.MountFail)
}

if ($Failed) {
    Write-Host "worldwalk: 存在失败项"
    exit 1
}
Write-Host "worldwalk: 全部通过"
exit 0

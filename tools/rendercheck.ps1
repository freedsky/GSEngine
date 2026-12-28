# GSEngine 离屏确定性帧哈希批量跑测（M16.0 回归尺子）
#
# 用法（仓库根）：
#   powershell -ExecutionPolicy Bypass -File tools\rendercheck.ps1
#   powershell -ExecutionPolicy Bypass -File tools\rendercheck.ps1 -Scenes scenes/demo_lighting.scene -Backends opengl
#
# 每个（场景 × 后端）跑一次 GSEngineEditor.exe --rendercheck，解析输出的
#   RENDERCHECK scene=.. api=.. view=.. frame=.. size=.. pixels=.. hash=..
# 并打印汇总表；任一场景未拿到哈希或进程超时 → 脚本返回 1。
# 注意：哈希只做「同后端自比对」（改造前后逐位一致）；GL 与 VK 之间不做逐位比较。

param(
    [string]$Exe = "x64\Debug\GSEngineEditor.exe",
    [string[]]$Scenes = @(
        "scenes/demo.scene",
        "scenes/demo_models.scene",
        "scenes/demo_mixed.scene",
        "scenes/demo_alpha_test.scene",
        "scenes/demo_translucent.scene",
        "scenes/demo_post.scene",
        "scenes/demo_lighting.scene"
    ),
    [string[]]$Backends = @("opengl", "vulkan"),
    # M16.3 世界模式对照项（--rendercheck-world；空数组 = 跳过世界项）
    # M16.4 追加 demo_models 世界（地形世界 + 纯实体世界各一）
    [string[]]$Worlds = @(
        "worlds/world_demo/world_demo.world",
        "worlds/demo_models/demo_models.world"
    ),
    [int]$Frame = 64,
    [string]$Size = "1280x720",
    [int]$TimeoutSec = 180,
    # M17.0：世界项传 --lod0 强制地形 LOD0（M17.2 起生效；M17.0 只记日志，哈希不变）
    [switch]$Lod0
)

$ErrorActionPreference = "Stop"
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }

$Root = Split-Path -Parent $PSScriptRoot
$ExePath = Join-Path $Root $Exe
if (-not (Test-Path -LiteralPath $ExePath)) {
    Write-Host "未找到编辑器可执行文件: $ExePath"
    exit 2
}

$Results = @()
$Failed = $false

# 跑一项（场景或世界）：$ArgLine 为 --rendercheck= 或 --rendercheck-world=
function Invoke-CheckItem([string]$Backend, [string]$Label, [string]$ArgLine) {
    $LogFile = [System.IO.Path]::GetTempFileName()
    $ExtraArgs = @()
    if ($Lod0) { $ExtraArgs += "--lod0" }
    $Args = @(
        "--api=$Backend",
        $ArgLine,
        "--frame=$Frame",
        "--size=$Size"
    ) + $ExtraArgs
    $Proc = Start-Process -FilePath $ExePath -ArgumentList $Args -WorkingDirectory $Root `
        -RedirectStandardOutput $LogFile -NoNewWindow -PassThru
    $Exited = $Proc.WaitForExit($TimeoutSec * 1000)
    if (-not $Exited) {
        try { $Proc.Kill() } catch { }
        Write-Host ("[FAIL] {0} {1}: 超时 {2}s" -f $Label, $Backend, $TimeoutSec)
        $script:Failed = $true
    }
    $Text = ""
    if (Test-Path -LiteralPath $LogFile) {
        $Text = Get-Content -LiteralPath $LogFile -Raw -Encoding UTF8
        Remove-Item -LiteralPath $LogFile -Force -ErrorAction SilentlyContinue
    }
    $Match = [regex]::Match($Text,
        "RENDERCHECK scene=(\S+) api=(\S+) view=(\S+) frame=(\d+) size=(\S+) pixels=(\d+) hash=([0-9A-F]{16})")
    if (-not $Match.Success) {
        $Code = if ($Exited) { $Proc.ExitCode } else { "timeout" }
        Write-Host ("[FAIL] {0} {1}: 未取得 RENDERCHECK 行（exit={2}）" -f $Label, $Backend, $Code)
        $script:Failed = $true
        return
    }
    $Line = [pscustomobject]@{
        Scene  = $Match.Groups[1].Value
        Api    = $Match.Groups[2].Value
        View   = $Match.Groups[3].Value
        Frame  = $Match.Groups[4].Value
        Size   = $Match.Groups[5].Value
        Hash   = $Match.Groups[7].Value
    }
    $script:Results += $Line
    Write-Host ("[ OK ] {0,-24} {1,-7} view={2,-3} frame={3} hash={4}" -f `
        $Line.Scene, $Line.Api, $Line.View, $Line.Frame, $Line.Hash)
}

foreach ($Backend in $Backends) {
    foreach ($Scene in $Scenes) {
        Invoke-CheckItem $Backend $Scene "--rendercheck=$Scene"
    }
    foreach ($World in $Worlds) {
        Invoke-CheckItem $Backend $World "--rendercheck-world=$World"
    }
}

Write-Host ""
Write-Host "==== rendercheck 汇总 ===="
foreach ($R in $Results) {
    Write-Host ("{0,-26} {1,-7} {2,-3} {3,-9} {4}" -f $R.Scene, $R.Api, $R.View, $R.Size, $R.Hash)
}

if ($Failed) {
    Write-Host "rendercheck: 存在失败项"
    exit 1
}
Write-Host "rendercheck: 全部通过"
exit 0

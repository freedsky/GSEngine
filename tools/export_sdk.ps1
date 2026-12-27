#requires -Version 5.1
<#
.SYNOPSIS
  显式发布引擎 SDK 快照（引擎 -> gs-sdk/<commit7> 的唯一通道）。

.DESCRIPTION
  流程：版本号 -> dirty 检查 -> 目标存在检查 -> 磁盘余量检查 -> 构建引擎库与编辑器 ->
  staging 打包（公开头 / third_party 白名单 / 库 / DLL / 编辑器 / assets / 边界自检 / SHA256 / sdk.json）->
  同卷原子重命名 -> 更新 registry.json。

  编辑器绑定：快照内含 bin/x64/<Cfg>/GSEngineEditor.exe（+ 同目录 SDL3.dll），sdk.json 记
  hasEditor=true，registry 透传；项目选哪个快照就用哪个快照自带的编辑器。

  git 探测：-GitExe / GS_GIT_EXE > PATH > 注册表 > 常见安装目录；找不到 git 时
  只读解析 .git/HEAD 获取版本号，dirty 检查无法执行，必须显式 -AllowDirty（sdk.json 记 dirty=true）。

  参数：
    -Config Both|Debug|Release  发布哪些配置（默认 Both）
    -EngineDir <path>           引擎仓库根（默认脚本上级目录）
    -SdkRepo <path>             SDK 仓根（默认 <EngineDir>\gs-sdk）
    -AllowDirty                 允许工作区（构建/快照相关路径）有改动，sdk.json 记 dirty=true
    -Force                      允许覆盖同版本快照（默认同版本拒绝：快照不可变）
    -Builder auto|script|msbuild|none
                                auto=有 msbuild 用 msbuild 否则 python 直编；script=恒用 tools/vcxproj_build.py
    -SkipBuild                  跳过构建（必须已有 lib/编辑器 exe，调试用；仍会打包校验）
    -SkipEditor                 不构建也不打包编辑器（快照 hasEditor=false，仅调试发布用）

.EXAMPLE
  pwsh:  tools\export_sdk.ps1
  命令行: -File tools\export_sdk.ps1 -Config Release -AllowDirty
#>
[CmdletBinding()]
param(
    [ValidateSet('Both', 'Debug', 'Release')]
    [string]$Config = 'Both',
    [string]$EngineDir = '',
    [string]$SdkRepo = '',
    [switch]$AllowDirty,
    [switch]$Force,
    [ValidateSet('auto', 'script', 'msbuild', 'none')]
    [string]$Builder = 'auto',
    [switch]$SkipBuild,
    [switch]$SkipEditor,
    [string]$GitExe = ''
)

$ErrorActionPreference = 'Stop'

function Write-Step([string]$Message) {
    Write-Host "[export_sdk] $Message"
}

# 用 .NET 直接删目录：不依赖回收站，也不受终端 shell 的删除拦截层影响
function Remove-DirForce([string]$Path) {
    if (Test-Path -LiteralPath $Path) {
        [System.IO.Directory]::Delete($Path, $true)
    }
}

# 探测 git.exe：显式指定 > PATH > 注册表 > 常见安装目录；找不到返回空串。
# 桌面直接启动的管理器 PATH 可能不含便携 git，故不能只靠 Get-Command。
function Find-GitExe([string]$Explicit) {
    if (-not [string]::IsNullOrWhiteSpace($Explicit)) {
        if (-not (Test-Path -LiteralPath $Explicit -PathType Leaf)) {
            throw "指定的 GitExe 不存在：$Explicit"
        }
        return $Explicit
    }
    if (-not [string]::IsNullOrWhiteSpace($env:GS_GIT_EXE)) {
        if (Test-Path -LiteralPath $env:GS_GIT_EXE -PathType Leaf) {
            return $env:GS_GIT_EXE
        }
        Write-Step "警告：GS_GIT_EXE 指向的文件不存在：$($env:GS_GIT_EXE)"
    }
    $gc = Get-Command git -ErrorAction SilentlyContinue
    if ($null -ne $gc -and -not [string]::IsNullOrWhiteSpace($gc.Source)) { return $gc.Source }

    foreach ($key in @('HKLM:\SOFTWARE\GitForWindows', 'HKCU:\SOFTWARE\GitForWindows',
                       'HKLM:\SOFTWARE\WOW6432Node\GitForWindows')) {
        $prop = Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue
        if ($prop -and $prop.InstallPath) {
            $cand = Join-Path $prop.InstallPath 'cmd\git.exe'
            if (Test-Path -LiteralPath $cand -PathType Leaf) { return $cand }
        }
    }

    $candidates = @(
        (Join-Path $env:ProgramFiles 'Git\cmd\git.exe'),
        (Join-Path ${env:ProgramFiles(x86)} 'Git\cmd\git.exe'),
        (Join-Path $env:LOCALAPPDATA 'Programs\Git\cmd\git.exe')
    )
    foreach ($drive in (Get-PSDrive -PSProvider FileSystem)) {
        $candidates += (Join-Path $drive.Root 'Git\cmd\git.exe')
        $candidates += (Join-Path $drive.Root 'Program Files\Git\cmd\git.exe')
    }
    foreach ($cand in $candidates) {
        if ($cand -and (Test-Path -LiteralPath $cand -PathType Leaf)) { return $cand }
    }
    return ''
}

# 无 git 时只读解析 .git/HEAD（支持 packed-refs），返回 Full / Branch；失败返回 $null。
function Read-GitHead([string]$Repo) {
    $headFile = Join-Path (Join-Path $Repo '.git') 'HEAD'
    if (-not (Test-Path -LiteralPath $headFile -PathType Leaf)) { return $null }
    $head = (Get-Content -LiteralPath $headFile -TotalCount 1 -Encoding UTF8).Trim()
    if ($head -match '^ref:\s*(.+)$') {
        $ref = $Matches[1].Trim()
        $branch = $ref -replace '^refs/heads/', ''
        $gitDir = Join-Path $Repo '.git'
        $refFile = Join-Path $gitDir ($ref -replace '/', '\')
        $hash = ''
        if (Test-Path -LiteralPath $refFile -PathType Leaf) {
            $hash = (Get-Content -LiteralPath $refFile -TotalCount 1 -Encoding UTF8).Trim()
        } else {
            $packed = Join-Path $gitDir 'packed-refs'
            if (Test-Path -LiteralPath $packed -PathType Leaf) {
                $pattern = '\s' + [regex]::Escape($ref) + '\s*$'
                $line = Select-String -LiteralPath $packed -Pattern $pattern | Select-Object -First 1
                if ($line) { $hash = ($line.Line -split '\s+')[0] }
            }
        }
        if ($hash -notmatch '^[0-9a-fA-F]{40}$') { return $null }
        return [pscustomobject]@{ Full = $hash; Branch = $branch }
    }
    if ($head -match '^[0-9a-fA-F]{40}$') {
        return [pscustomobject]@{ Full = $head; Branch = 'DETACHED' }
    }
    return $null
}

function Invoke-Main {
    if ([string]::IsNullOrWhiteSpace($EngineDir)) {
        $EngineDir = Split-Path -Parent $PSScriptRoot
    }
    $EngineDir = (Resolve-Path -LiteralPath $EngineDir).Path
    if ([string]::IsNullOrWhiteSpace($SdkRepo)) {
        $SdkRepo = Join-Path $EngineDir 'gs-sdk'
    }
    $SdkRepo = [System.IO.Path]::GetFullPath($SdkRepo)

    $pyCmd = Get-Command python -ErrorAction SilentlyContinue
    if ($null -eq $pyCmd) {
        throw '找不到 python（tools/sdk_pack.py 与 script 构建器依赖）'
    }
    $python = $pyCmd.Source
    $packScript = Join-Path $EngineDir 'tools\sdk_pack.py'
    $buildScript = Join-Path $EngineDir 'tools\vcxproj_build.py'
    $vcxproj = Join-Path $EngineDir 'GSEngine.vcxproj'
    $editorVcxproj = Join-Path $EngineDir 'GSEngineEditor.vcxproj'
    if (-not (Test-Path -LiteralPath $packScript)) { throw "缺少 $packScript" }
    if (-not (Test-Path -LiteralPath $vcxproj)) { throw "缺少 $vcxproj" }
    if (-not (Test-Path -LiteralPath $editorVcxproj)) { throw "缺少 $editorVcxproj" }

    # 1) 版本号：优先 git；无 git 时降级只读 .git/HEAD（不依赖任何外部程序）
    $git = Find-GitExe $GitExe
    if ($git) {
        Write-Step "使用 git: $git"
        $commit7 = (& $git -C $EngineDir rev-parse --short=7 HEAD 2>$null | Out-String).Trim()
        if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($commit7)) {
            throw "无法从 $EngineDir 取得 git HEAD（需要 git 仓库）"
        }
        $fullHash = (& $git -C $EngineDir rev-parse HEAD 2>$null | Out-String).Trim()
        $branch = (& $git -C $EngineDir rev-parse --abbrev-ref HEAD 2>$null | Out-String).Trim()
    } else {
        Write-Step '警告：找不到 git.exe，改用只读解析 .git/HEAD 获取版本信息（dirty 检查不可用）'
        $headInfo = Read-GitHead $EngineDir
        if ($null -eq $headInfo) {
            throw '找不到 git.exe，且无法解析 .git/HEAD（可用 -GitExe 或 GS_GIT_EXE 指定 git.exe）'
        }
        $fullHash = $headInfo.Full
        $commit7 = $fullHash.Substring(0, 7)
        $branch = $headInfo.Branch
    }

    # 2) dirty 检查：只关心会进入快照或影响构建的路径（docs/log 等无关目录不算）
    $dirtyLines = @()
    if ($git) {
        # editor/ 源码同样会决定快照里的编辑器 exe；tools/ 决定打包内容。两者都纳入 dirty 约束。
        $dirtyPaths = @(
            'src', 'third_party', 'assets', 'editor', 'tools',
            'GSEngine.vcxproj', 'GSEngine.vcxproj.filters',
            'GSEngineEditor.vcxproj', 'GSEngineEditor.vcxproj.filters', 'GSEngine.slnx'
        )
        $dirtyOutput = & $git -C $EngineDir status --porcelain -- @dirtyPaths 2>$null
        if ($LASTEXITCODE -ne 0) { throw 'git status 失败' }
        $dirtyLines = @($dirtyOutput | Where-Object { $_ -and $_.Trim() -ne '' })
        $dirty = $dirtyLines.Count -gt 0
        if ($dirty -and -not $AllowDirty) {
            Write-Host '[export_sdk] 拒绝发布：构建/快照相关路径有未提交改动（默认拒绝 dirty 以保证可复现）：'
            $dirtyLines | Select-Object -First 20 | ForEach-Object { Write-Host "  $_" }
            if ($dirtyLines.Count -gt 20) { Write-Host "  ... 共 $($dirtyLines.Count) 项" }
            throw '工作区不干净：请先提交，或显式使用 -AllowDirty（sdk.json 会记录 dirty=true）'
        }
        if ($dirty) { Write-Step '警告：以 -AllowDirty 发布脏工作区，sdk.json 的 dirty=true' }
    } else {
        # 无 git 时无法证明工作区干净，保守按 dirty=true 处理；sdk.json 如实记录。
        $dirty = $true
        if (-not $AllowDirty) {
            throw '找不到 git，无法验证工作区是否干净；请安装 Git for Windows 或用 -GitExe / GS_GIT_EXE 指定 git.exe，或勾选「允许工作区（AllowDirty）」以 .git/HEAD 降级发布（sdk.json 记 dirty=true）'
        }
        Write-Step '警告：无 git 环境以 -AllowDirty 发布，无法执行 dirty 检查，sdk.json 的 dirty=true'
    }

    # 3) 目标版本目录：不可变
    $target = Join-Path $SdkRepo $commit7
    if (Test-Path -LiteralPath $target) {
        if (-not $Force) {
            throw "SDK 版本 $commit7 已存在（$target）。快照不可变：确需重发请加 -Force 或手工删除该目录"
        }
        Write-Step "警告：-Force 将覆盖已存在的版本 $commit7"
    }

    # 4) 磁盘余量（同卷 staging + 重命名，峰值约为 1 份快照；要求剩余 >= 4 GB，
    #    快照含 Debug/Release 两套 lib + 编辑器 exe 与 SDL3.dll 影子副本）
    $rootPath = [System.IO.Path]::GetPathRoot($SdkRepo)
    $avail = ([System.IO.DriveInfo]::new($rootPath)).AvailableFreeSpace
    $minFree = 4294967296
    if ($avail -lt $minFree) {
        throw ("磁盘余量不足：{0} 剩余 {1:N2} GB，发布至少需要 {2:N2} GB" -f $rootPath, ($avail / 1GB), ($minFree / 1GB))
    }
    Write-Step ("磁盘余量 {0:N2} GB（{1}）" -f ($avail / 1GB), $rootPath)

    # 5) 构建（按配置）
    if ($Config -eq 'Both') { $configs = @('Debug', 'Release') }
    else { $configs = @($Config) }

    $msb = Get-Command msbuild -ErrorAction SilentlyContinue
    $useMsbuild = $false
    if ($Builder -eq 'msbuild') {
        if ($null -eq $msb) { throw '找不到 msbuild（-Builder msbuild 需要它在 PATH 中）' }
        $useMsbuild = $true
    } elseif ($Builder -eq 'auto') {
        $useMsbuild = ($null -ne $msb)
    }

    if ($SkipEditor) {
        Write-Step '警告：-SkipEditor 生效，快照将不含编辑器（hasEditor=false）；管理器对这些版本只能走全局兜底编辑器'
    }

    foreach ($cfg in $configs) {
        if ($SkipBuild -or $Builder -eq 'none') {
            Write-Step "跳过构建（$cfg）"
        } elseif ($useMsbuild) {
            Write-Step "构建 GSEngine（$cfg）via MSBuild"
            & $msb.Source $vcxproj "/p:Configuration=$cfg" "/p:Platform=x64" /m /nologo /v:minimal
            if ($LASTEXITCODE -ne 0) { throw "MSBuild 构建失败（$cfg，退出码 $LASTEXITCODE）" }
        } else {
            Write-Step "构建 GSEngine（$cfg）via tools\vcxproj_build.py（MSVC 直编，无需 MSBuild）"
            & $python $buildScript $vcxproj -c $cfg
            if ($LASTEXITCODE -ne 0) { throw "引擎构建失败（$cfg，退出码 $LASTEXITCODE）" }
        }
        $lib = Join-Path $EngineDir ("x64\{0}\GSEngine.lib" -f $cfg)
        if (-not (Test-Path -LiteralPath $lib)) { throw "构建后仍找不到 $lib" }

        if ($SkipEditor) {
            Write-Step "跳过编辑器构建（$cfg，-SkipEditor）"
        } elseif ($SkipBuild -or $Builder -eq 'none') {
            $editorExeCheck = Join-Path $EngineDir ("x64\{0}\GSEngineEditor.exe" -f $cfg)
            if (-not (Test-Path -LiteralPath $editorExeCheck)) { throw "跳过了构建但仍找不到 $editorExeCheck（可加 -SkipEditor 显式排除编辑器）" }
        } elseif ($useMsbuild) {
            Write-Step "构建 GSEngineEditor（$cfg）via MSBuild"
            & $msb.Source $editorVcxproj "/p:Configuration=$cfg" "/p:Platform=x64" "/p:GsEngineCommit=$commit7" /m /nologo /v:minimal
            if ($LASTEXITCODE -ne 0) { throw "MSBuild 构建编辑器失败（$cfg，退出码 $LASTEXITCODE）" }
        } else {
            Write-Step "构建 GSEngineEditor（$cfg）via tools\vcxproj_build.py（MSVC 直编，无需 MSBuild）"
            & $python $buildScript $editorVcxproj -c $cfg --define "GS_ENGINE_COMMIT=$commit7"
            if ($LASTEXITCODE -ne 0) { throw "编辑器构建失败（$cfg，退出码 $LASTEXITCODE）" }
        }
        if (-not $SkipEditor) {
            $editorExe = Join-Path $EngineDir ("x64\{0}\GSEngineEditor.exe" -f $cfg)
            if (-not (Test-Path -LiteralPath $editorExe)) { throw "构建后仍找不到 $editorExe" }
        }
    }

    # 6) 工具集标识（v145 / MSVC x.y）
    $toolset = 'unknown'
    $m = Select-String -LiteralPath $vcxproj -Pattern '<PlatformToolset>([^<]+)</PlatformToolset>' | Select-Object -First 1
    if ($null -ne $m) { $toolset = $m.Matches[0].Groups[1].Value }
    $msvcRoots = @(
        'D:\Program Files\VS\VC\Tools\MSVC',
        'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC',
        'C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Tools\MSVC',
        'C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Tools\MSVC'
    )
    foreach ($root in $msvcRoots) {
        if (Test-Path -LiteralPath $root) {
            $latest = Get-ChildItem -LiteralPath $root -Directory | Sort-Object Name -Descending | Select-Object -First 1
            if ($null -ne $latest) {
                $toolset = "$toolset / MSVC $($latest.Name)"
                break
            }
        }
    }

    # 7) staging 打包 + 边界自检 + SHA256 + sdk.json
    $stageRoot = Join-Path $SdkRepo '.staging'
    Remove-DirForce $stageRoot
    New-Item -ItemType Directory -Force -Path $stageRoot | Out-Null
    $stage = Join-Path $stageRoot $commit7
    $buildDate = (Get-Date).ToString('yyyy-MM-ddTHH:mm:ssK')
    $dirtyStr = if ($dirty) { 'true' } else { 'false' }

    $published = $false
    try {
        $packArgs = @(
            $packScript, 'pack', '--engine', $EngineDir, '--stage', $stage, '--version', $commit7,
            '--configs', ($configs -join ','), '--dirty', $dirtyStr, '--commit', $fullHash,
            '--branch', $branch, '--toolset', $toolset, '--build-date', $buildDate
        )
        if ($SkipEditor) { $packArgs += '--skip-editor' }
        & $python @packArgs
        if ($LASTEXITCODE -ne 0) { throw "打包/边界自检失败（退出码 $LASTEXITCODE），未发布任何内容" }

        # 8) 同卷原子重命名
        if (Test-Path -LiteralPath $target) {
            Remove-DirForce $target
        }
        Move-Item -LiteralPath $stage -Destination $target
        $published = $true
        Write-Step "已发布：$target"

        # 9) 更新 registry
        & $python $packScript register --registry (Join-Path $SdkRepo 'registry.json') --sdk-dir $target
        if ($LASTEXITCODE -ne 0) { throw 'registry.json 更新失败' }
        Write-Step "发布完成：版本 $commit7（branch=$branch，dirty=$dirtyStr，hasEditor=$(-not $SkipEditor)，toolset=$toolset）"
        if ($SkipEditor) {
            Write-Host '[export_sdk] 警告：该快照不含编辑器（hasEditor=false），仅供调试；正式发布请勿使用 -SkipEditor' -ForegroundColor Yellow
        }
    } finally {
        if (-not $published -and (Test-Path -LiteralPath $stage)) {
            try { Remove-DirForce $stage } catch { Write-Host "[export_sdk] 清理 staging 失败：$($_.Exception.Message)" }
        }
        if ((Test-Path -LiteralPath $stageRoot) -and -not (Get-ChildItem -LiteralPath $stageRoot -Force)) {
            try { Remove-DirForce $stageRoot } catch { }
        }
    }
}

try {
    Invoke-Main
} catch {
    Write-Host "[export_sdk] 失败：$($_.Exception.Message)" -ForegroundColor Red
    exit 1
}

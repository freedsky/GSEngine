#requires -Version 5.1
<#
.SYNOPSIS
  用模板创建游戏项目（读 template/<模板>/、替换占位符、从 SDK 快照复制资源基线）。

.DESCRIPTION
  - 项目引用已发布的 SDK 快照（默认取 registry.json 最新版本，可用 -SdkVersion 指定）；
  - 模板取自 <引擎>/template/<目录>/template.json，-Template 传模板 id（默认 game-template，可选 jrpg-template 等）；
  - 生成的 vcxproj 只在 GSSDK_DIR 一行出现 SDK 路径：同盘用相对路径，跨盘用绝对路径；
  - -Embed 会把快照复制进 <项目>\engine-sdk\（文件只读）并把引用切成 local://engine-sdk；
  - -Location 默认 D:\games（可在创建时改）。

.EXAMPLE
  tools\create_project.ps1 -Name Demo2
  tools\create_project.ps1 -Name "Demo Two" -Location "D:\games\测试 目录\深度"
  tools\create_project.ps1 -Name JrpgDemo -Template jrpg-template
  tools\create_project.ps1 -Name Demo2 -SdkVersion 607fd9e
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Name,
    [string]$Location = '',
    [string]$SdkVersion = '',
    [string]$SdkRepo = '',
    [string]$EngineDir = '',
    [string]$Template = 'game-template',
    [switch]$Embed,
    [switch]$GitInit,
    [string]$GitExe = ''
)

$ErrorActionPreference = 'Stop'

function Write-Step([string]$Message) {
    Write-Host "[create_project] $Message"
}

# embed 快照约定为只读（与管理器「锁定到项目」一致，见方案书 R8）；
# 失败清理项目目录前要先去掉只读位，否则 Directory.Delete 会抛异常留下半成品。
function Set-TreeReadOnly([string]$Root) {
    Get-ChildItem -LiteralPath $Root -Recurse -File -Force -ErrorAction SilentlyContinue | ForEach-Object {
        try { $_.IsReadOnly = $true } catch { Write-Step "警告：无法设置只读: $($_.FullName)" }
    }
}

function Clear-TreeReadOnly([string]$Root) {
    if (-not (Test-Path -LiteralPath $Root)) { return }
    Get-ChildItem -LiteralPath $Root -Recurse -File -Force -ErrorAction SilentlyContinue | ForEach-Object {
        try { $_.IsReadOnly = $false } catch { }
    }
}

function Get-RelativeOrAbsolute([string]$fromDir, [string]$toDir) {
    $fromFull = [System.IO.Path]::GetFullPath($fromDir).TrimEnd('\')
    $toFull = [System.IO.Path]::GetFullPath($toDir).TrimEnd('\')
    $rootA = [System.IO.Path]::GetPathRoot($fromFull)
    $rootB = [System.IO.Path]::GetPathRoot($toFull)
    if ($rootA -ieq $rootB) {
        try {
            $baseUri = New-Object System.Uri($fromFull + '\')
            $toUri = New-Object System.Uri($toFull + '\')
            $rel = [System.Uri]::UnescapeDataString($baseUri.MakeRelativeUri($toUri).ToString())
            if ($rel -notmatch '^[A-Za-z]+:') {
                return ($rel -replace '/', '\')
            }
        } catch { }
    }
    return $toFull
}

function Invoke-Main {
    # ---- 基本参数 ----
    $Name = $Name.Trim()
    if ([string]::IsNullOrWhiteSpace($Name)) { throw '项目名不能为空' }
    if ($Name -match '[<>:"/\\|?*]' -or $Name.Contains([char]0)) {
        throw "项目名含非法字符（不能含 < > : `" / \\ | ? *）: $Name"
    }
    if ($Name.EndsWith('.') -or $Name.EndsWith(' ')) { throw "项目名不能以点或空格结尾: $Name" }
    if ($Name -match '^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])$') { throw "项目名是系统保留名: $Name" }

    if ([string]::IsNullOrWhiteSpace($EngineDir)) {
        $EngineDir = Split-Path -Parent $PSScriptRoot
    }
    $EngineDir = (Resolve-Path -LiteralPath $EngineDir).Path
    $templateRoot = Join-Path $EngineDir 'template'
    if (-not (Test-Path -LiteralPath $templateRoot)) { throw "找不到模板根目录: $templateRoot" }
    # 模板布局：template/<目录>/template.json（可放多个模板，按 id 匹配 -Template）
    $templateDirs = @()
    foreach ($child in Get-ChildItem -LiteralPath $templateRoot -Directory -ErrorAction SilentlyContinue) {
        if (Test-Path -LiteralPath (Join-Path $child.FullName 'template.json')) {
            $templateDirs += $child.FullName
        }
    }
    if ($templateDirs.Count -eq 0) { throw "模板根目录下没有任何模板（缺少 <目录>/template.json）: $templateRoot" }

    $templateDir = $null
    $templateMeta = $null
    $available = @()
    foreach ($dir in $templateDirs) {
        $meta = Get-Content -LiteralPath (Join-Path $dir 'template.json') -Raw -Encoding UTF8 | ConvertFrom-Json
        $metaId = [string]$meta.id
        if (-not [string]::IsNullOrWhiteSpace($metaId)) { $available += $metaId }
        if ($metaId -eq $Template) {
            $templateDir = $dir
            $templateMeta = $meta
        }
    }
    if ($null -eq $templateDir) {
        throw "模板不存在: $Template（可用: $($available -join ', ')）"
    }
    if ([string]::IsNullOrWhiteSpace($SdkRepo)) {
        $SdkRepo = Join-Path $EngineDir 'gs-sdk'
    }
    $SdkRepo = [System.IO.Path]::GetFullPath($SdkRepo)

    # 模板元信息
    $templateId = [string]$templateMeta.id
    $templateVersion = [string]$templateMeta.version
    $templateName = if (-not [string]::IsNullOrWhiteSpace([string]$templateMeta.name)) { [string]$templateMeta.name } else { $templateId }

    # ---- SDK 版本解析 ----
    $registryPath = Join-Path $SdkRepo 'registry.json'
    if (-not (Test-Path -LiteralPath $registryPath)) {
        throw "找不到 SDK registry：$registryPath（先运行 tools\export_sdk.ps1 发布版本）"
    }
    $registry = Get-Content -LiteralPath $registryPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $versions = @($registry.versions)
    if ($versions.Count -eq 0) { throw 'registry.json 里没有任何已发布版本（先运行 export_sdk.ps1）' }
    if ([string]::IsNullOrWhiteSpace($SdkVersion)) {
        $SdkVersion = [string]$versions[0].version
    } else {
        $hit = @($versions | Where-Object { $_.version -eq $SdkVersion })
        if ($hit.Count -eq 0) {
            $avail = ($versions | ForEach-Object { $_.version }) -join ', '
            throw "SDK 版本 $SdkVersion 不存在（本机可用: $avail）"
        }
    }
    $snapshotDir = Join-Path $SdkRepo $SdkVersion
    if (-not (Test-Path -LiteralPath (Join-Path $snapshotDir 'sdk.json'))) {
        throw "SDK 快照目录不完整（缺 sdk.json）: $snapshotDir"
    }
    $sdkMeta = Get-Content -LiteralPath (Join-Path $snapshotDir 'sdk.json') -Raw -Encoding UTF8 | ConvertFrom-Json

    # ---- 项目路径 ----
    if ([string]::IsNullOrWhiteSpace($Location)) { $Location = 'D:\games' }
    $Location = [System.IO.Path]::GetFullPath($Location)
    $projectDir = Join-Path $Location $Name
    if (Test-Path -LiteralPath $projectDir) {
        throw "目标项目目录已存在: $projectDir（换名字或先删除旧目录）"
    }

    # ---- SDK 引用方式 ----
    if ($Embed) {
        $sdkRef = 'local://engine-sdk'
        $gsSdkDir = '$(ProjectDir)engine-sdk\'
        $gsSdkDirTests = '$(ProjectDir)..\engine-sdk\'
        $gsSdkDirScripts = '$(ProjectDir)..\engine-sdk\'
    } else {
        $sdkRef = "gs-sdk://$SdkVersion"
        $rel = Get-RelativeOrAbsolute $projectDir $snapshotDir
        $gsSdkDir = ($rel.TrimEnd('\')) + '\'
        # 子目录工程（tests/Tests.vcxproj）的 ProjectDir 在 tests\ 下，需按 tests 目录重新求相对路径
        $testsProjectDir = Join-Path $projectDir 'tests'
        $relTests = Get-RelativeOrAbsolute $testsProjectDir $snapshotDir
        $gsSdkDirTests = ($relTests.TrimEnd('\')) + '\'
        # S4.2：脚本工程（scripts/Scripts.csproj）的 ProjectDir 在 scripts\ 下
        $scriptsProjectDir = Join-Path $projectDir 'scripts'
        $relScripts = Get-RelativeOrAbsolute $scriptsProjectDir $snapshotDir
        $gsSdkDirScripts = ($relScripts.TrimEnd('\')) + '\'
    }

    $placeholders = @{
        '{{PROJECT_NAME}}'     = $Name
        '{{GUID}}'             = ([guid]::NewGuid().ToString().ToUpper())
        '{{TESTS_GUID}}'       = ([guid]::NewGuid().ToString().ToUpper())
        '{{GSSDK_DIR}}'        = $gsSdkDir
        '{{GSSDK_DIR_TESTS}}'  = $gsSdkDirTests
        '{{GSSDK_DIR_SCRIPTS}}' = $gsSdkDirScripts
        '{{SCRIPTS_GUID}}'     = ([guid]::NewGuid().ToString().ToUpper())
        '{{SDK_REF}}'          = $sdkRef
        '{{SDK_VERSION}}'      = $SdkVersion
        '{{TEMPLATE_ID}}'      = $templateId
        '{{TEMPLATE_VERSION}}' = $templateVersion
        '{{TEMPLATE_NAME}}'    = $templateName
        '{{DATE}}'             = (Get-Date).ToString('yyyy-MM-dd')
    }

    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    $written = 0

    New-Item -ItemType Directory -Force -Path $projectDir | Out-Null
    try {
        # ---- 按模板生成文本文件 ----
        $templateFiles = Get-ChildItem -LiteralPath $templateDir -Recurse -File | Where-Object { $_.Name -ne 'template.json' }
        foreach ($file in $templateFiles) {
            $rel = $file.FullName.Substring($templateDir.Length).TrimStart('\')
            $outRel = $rel -replace '\.tmpl$', ''
            if ($outRel -ieq 'project.vcxproj') { $outRel = "$Name.vcxproj" }
            elseif ($outRel -ieq 'project.slnx') { $outRel = "$Name.slnx" }
            $text = [System.IO.File]::ReadAllText($file.FullName, [System.Text.Encoding]::UTF8)
            foreach ($key in $placeholders.Keys) {
                $text = $text.Replace($key, [string]$placeholders[$key])
            }
            $dst = Join-Path $projectDir $outRel
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
            [System.IO.File]::WriteAllText($dst, $text, $utf8NoBom)
            $written++
        }

        # ---- 从快照复制资源基线（不含引擎 demo/test 场景；场景用模板自带 main.scene） ----
        $snapAssets = Join-Path $snapshotDir 'assets'
        $dstAssets = Join-Path $projectDir 'assets'
        New-Item -ItemType Directory -Force -Path $dstAssets | Out-Null
        foreach ($sub in @('shaders', 'textures', 'fonts', 'data')) {
            $srcSub = Join-Path $snapAssets $sub
            if (-not (Test-Path -LiteralPath $srcSub)) { throw "SDK 快照缺少资源目录: $srcSub" }
            Copy-Item -LiteralPath $srcSub -Destination (Join-Path $dstAssets $sub) -Recurse -Force
        }
        $mainScene = Join-Path $dstAssets 'scenes\main.scene'
        if (-not (Test-Path -LiteralPath $mainScene)) { throw "模板缺少 assets\scenes\main.scene" }

        # ---- embed：整份快照复制进项目 ----
        if ($Embed) {
            Write-Step "embed 模式：复制快照到 $projectDir\engine-sdk（约 $([math]::Round($sdkMeta.sizeBytes / 1MB)) MB，文件只读）"
            $embedDir = Join-Path $projectDir 'engine-sdk'
            Copy-Item -LiteralPath $snapshotDir -Destination $embedDir -Recurse -Force
            Set-TreeReadOnly $embedDir
        }

        # ---- 可选 git 初始化 ----
        if ($GitInit) {
            $git = $null
            if (-not [string]::IsNullOrWhiteSpace($GitExe)) { $git = $GitExe }
            if (-not $git -and $env:GS_GIT_EXE) { $git = $env:GS_GIT_EXE }
            if (-not $git) {
                $gc = Get-Command git -ErrorAction SilentlyContinue
                if ($null -ne $gc) { $git = $gc.Source }
            }
            if (-not $git) { Write-Step '警告：找不到 git，跳过 -GitInit' }
            else {
                & $git init -q $projectDir
                if ($LASTEXITCODE -ne 0) { Write-Step '警告：git init 失败' }
            }
        }
    } catch {
        # 失败时清理半成品项目目录（仅清理本次新建的目录；embed 文件只读需先解除）
        try {
            if (Test-Path -LiteralPath $projectDir) {
                Clear-TreeReadOnly $projectDir
                [System.IO.Directory]::Delete($projectDir, $true)
            }
        } catch { }
        throw
    }

    Write-Step "项目已创建: $projectDir"
    Write-Step "  项目名: $Name | 模板: $templateId v$templateVersion（$templateName） | 文件: $written 个模板文件 + 资源基线"
    Write-Step "  SDK 引用: $sdkRef（版本 $SdkVersion，$($sdkMeta.engineCommit.Substring(0, 7))，工具集 $($sdkMeta.toolset)）"
    Write-Step "  GSSDK_DIR: $gsSdkDir"
    Write-Step "  下一步: 用 VS 打开 $projectDir\$Name.slnx 直接 F5；切换 SDK 版本后删除 build\ 与 .vs\ 重编"
}

try {
    Invoke-Main
} catch {
    Write-Host "[create_project] 失败：$($_.Exception.Message)" -ForegroundColor Red
    exit 1
}

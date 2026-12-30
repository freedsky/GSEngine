# Build managed script assemblies (GsScripting reference assembly + test fixture)
# and copy runtime artifacts next to the editor exe.
# Usage: powershell -ExecutionPolicy Bypass -File tools\build_scripts.ps1 [-Config Debug|Release]
# Uses project-local .NET SDK (<repo>/.dotnet/dotnet.exe), or GS_DOTNET_ROOT / PATH dotnet.
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Debug'
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$dotnet = Join-Path $repo '.dotnet\dotnet.exe'
if (-not (Test-Path $dotnet)) {
    $cmd = Get-Command dotnet -ErrorAction SilentlyContinue
    if ($null -eq $cmd) {
        Write-Error "dotnet not found: neither $dotnet nor PATH"
    }
    $dotnet = $cmd.Source
}

$env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'
$env:DOTNET_NOLOGO = '1'
$env:DOTNET_SKIP_FIRST_TIME_EXPERIENCE = '1'

$outDir = Join-Path $repo "x64\$Config"
if (-not (Test-Path $outDir)) {
    New-Item -ItemType Directory -Path $outDir | Out-Null
}

$gsProj = Join-Path $repo 'src\scripting\managed\GsScripting\GsScripting.csproj'
$fixtureProj = Join-Path $repo 'tests\fixtures\ScriptFixture\ScriptFixture.csproj'

& $dotnet build $gsProj -c $Config --nologo
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $dotnet build $fixtureProj -c $Config --nologo
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$gsOut = Join-Path $repo "src\scripting\managed\GsScripting\bin\$Config\net10.0\GsScripting.dll"
$gsRefOut = Join-Path $repo "src\scripting\managed\GsScripting\obj\$Config\net10.0\ref\GsScripting.dll"
$fixtureOut = Join-Path $repo "tests\fixtures\ScriptFixture\bin\$Config\net10.0\ScriptFixture.dll"
Copy-Item -Force $gsOut (Join-Path $outDir 'GsScripting.dll')
if (-not (Test-Path $gsRefOut)) { Write-Error "reference assembly not found: $gsRefOut" }
$refDir = Join-Path $outDir 'ref'
if (-not (Test-Path $refDir)) { New-Item -ItemType Directory -Path $refDir | Out-Null }
Copy-Item -Force $gsRefOut (Join-Path $refDir 'GsScripting.dll')
Copy-Item -Force $fixtureOut (Join-Path $outDir 'ScriptFixture.dll')
# Editor/game host auto-loads exeDir\Scripts.dll; dev fixture doubles as Scripts.dll.
Copy-Item -Force $fixtureOut (Join-Path $outDir 'Scripts.dll')
$runtimeConfig = Join-Path $repo 'assets\scripting\gsscript.runtimeconfig.json'
Copy-Item -Force $runtimeConfig (Join-Path $outDir 'gsscript.runtimeconfig.json')

Write-Host "[build_scripts] $Config -> $outDir (GsScripting.dll, ScriptFixture.dll, gsscript.runtimeconfig.json)"

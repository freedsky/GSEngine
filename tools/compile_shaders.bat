@echo off
chcp 65001 >nul
setlocal EnableExtensions

rem ============================================================================
rem 重新编译 Vulkan 着色器：assets\shaders\vk\{sprite,mesh,mesh_instanced,shadowdepth,shadowdebug,ui,post*}.{vert,frag} -> *.spv
rem
rem 需要本机已安装 Vulkan SDK（提供 Bin\glslc.exe）。
rem 构建 GSEngine 本身**不需要**这个脚本，也不需要 SDK：
rem   - third_party 已内置 Vulkan-Headers + volk（运行时动态加载 vulkan-1.dll）+ VMA；
rem   - .spv 已随仓库提交，只有改了 assets\shaders\vk\*.vert|frag 才需要重编。
rem ============================================================================

set "ROOT=%~dp0.."
set "GLSLC="

rem 1) 优先用 VULKAN_SDK 环境变量里的 glslc
if defined VULKAN_SDK if exist "%VULKAN_SDK%\Bin\glslc.exe" set "GLSLC=%VULKAN_SDK%\Bin\glslc.exe"
if defined GLSLC goto :found

rem 2) 否则用 PATH 里的 glslc
where glslc.exe >nul 2>nul
if not errorlevel 1 set "GLSLC=glslc.exe"

:found
if not defined GLSLC (
    echo [错误] 找不到 glslc.exe。
    echo        请安装 Vulkan SDK（内含 Shader Toolchain），并确认 VULKAN_SDK 指向安装目录，
    echo        或把 "%%VULKAN_SDK%%\Bin" 加进 PATH。
    exit /b 1
)

echo 使用编译器: %GLSLC%

"%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\sprite.vert" -o "%ROOT%\assets\shaders\vk\sprite.vert.spv"
if errorlevel 1 exit /b 1
"%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\sprite.frag" -o "%ROOT%\assets\shaders\vk\sprite.frag.spv"
if errorlevel 1 exit /b 1

"%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\mesh.vert" -o "%ROOT%\assets\shaders\vk\mesh.vert.spv"
if errorlevel 1 exit /b 1
"%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\mesh.frag" -o "%ROOT%\assets\shaders\vk\mesh.frag.spv"
if errorlevel 1 exit /b 1

"%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\mesh_instanced.vert" -o "%ROOT%\assets\shaders\vk\mesh_instanced.vert.spv"
if errorlevel 1 exit /b 1
"%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\mesh_instanced.frag" -o "%ROOT%\assets\shaders\vk\mesh_instanced.frag.spv"
if errorlevel 1 exit /b 1

"%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\shadowdepth.vert" -o "%ROOT%\assets\shaders\vk\shadowdepth.vert.spv"
if errorlevel 1 exit /b 1
"%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\shadowdepth.frag" -o "%ROOT%\assets\shaders\vk\shadowdepth.frag.spv"
if errorlevel 1 exit /b 1
"%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\shadowdebug.vert" -o "%ROOT%\assets\shaders\vk\shadowdebug.vert.spv"
if errorlevel 1 exit /b 1
"%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\shadowdebug.frag" -o "%ROOT%\assets\shaders\vk\shadowdebug.frag.spv"
if errorlevel 1 exit /b 1

"%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\ui.vert" -o "%ROOT%\assets\shaders\vk\ui.vert.spv"
if errorlevel 1 exit /b 1
"%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\ui.frag" -o "%ROOT%\assets\shaders\vk\ui.frag.spv"
if errorlevel 1 exit /b 1

rem M15.5 后处理链：共用 post.vert + post_<effect>.frag
"%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\post.vert" -o "%ROOT%\assets\shaders\vk\post.vert.spv"
if errorlevel 1 exit /b 1
for %%F in (post_prefilter post_down post_up post_combine post_tonemap post_grading post_fxaa post_present) do (
    "%GLSLC%" --target-env=vulkan1.1 -O "%ROOT%\assets\shaders\vk\%%F.frag" -o "%ROOT%\assets\shaders\vk\%%F.frag.spv"
    if errorlevel 1 exit /b 1
)
echo.
echo 完成：已更新 assets\shaders\vk\sprite、mesh、mesh_instanced、shadowdepth、shadowdebug、ui 与 post 系列 .spv
endlocal

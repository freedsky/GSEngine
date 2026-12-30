// GSEngine 编辑器入口：Application + EditorLayer。
//
// 参数：
//   --api=gl|vulkan|auto   图形后端（默认 opengl；auto 由引擎按可用性选择）
//   --open=<path>  启动后打开的场景/世界路径（相对 assets/ 或绝对路径；按扩展名识别 .scene/.world，R2.4 统一入口）
//   --world=<path> M16.4/R2.4 兼容别名：同 --open=<.world>（优先于 --open）
//   --project=<dir> 项目模式（M4）：资源根=<dir>/assets（进程内 GS_ASSETS），
//                  editor.settings.json 与 imgui.ini 落 <dir>/.editor，场景保存全在项目内
//   --fixeddt=<秒> 覆盖固定步长（默认 1/60）
//   --maxfixedsteps=<n> 覆盖单帧最大固定步数（默认 5）
//   --rendercheck=<scene>  M16.0 帧哈希模式（见 editor/core/RenderCheck.h）：跳过 ImGui 与编辑器
//                  叠加层，离屏渲染固定 N 帧后回读 RGBA8 算哈希并关窗；此时 --open 被忽略
//   --frame=<n>    --rendercheck 取第 n 帧（1 起，默认 64）
//   --size=WxH     --rendercheck 离屏分辨率（默认 1280x720）
//   --view=auto|2d|3d  --rendercheck 视图模式（默认 auto：场景有 Camera 实体走 3D，否则 2D）
//   --out=<bmp>    --rendercheck 可选：把第 n 帧写成 BMP 供目测
//   --rendercheck-world=<world>  M16.3 世界模式帧哈希：空场景 + WorldHost 流送挂载世界后
//                  离屏渲染取第 n 帧（且流送收敛后）回读哈希并关窗；--view 固定 3D 场景相机
//   --lod0         M17.2：世界模式由 TerrainSystem 强制全部驻留地形 tile 使用 LOD0（含 skirt）
//   --lod-scene=corner|  M17.2：LOD 验收场景，自由相机置于 terrain 东北角 cell(1,1) 上空看原点
//     lod2                corner=默认阈值（4 LOD0+12 LOD1）；lod2=阈值收紧（4 LOD0+12 LOD2）
//   --worldwalk[=<秒>]  M16.3 世界走查（默认 60 s）：相机匀速穿越地形，逐帧统计耗时；
//                  世界缺省 worlds/world_demo/world_demo.world（或与 --rendercheck-world 同用）；
//                  --walk-out=<dir> 每 --walk-interval 秒（默认 5）写 BMP 采样供目测
//   --gen-world[=<dir>]  M16.3 生成验收世界 world_demo（默认 assets/worlds/world_demo；
//                  --gen-source=<scene> 源场景，默认 scenes/demo_lighting.scene）后退出
//   --pack-world=<scene>  M16.4 把场景打包为世界（默认输出 assets/worlds/<name>，
//                  --pack-out=<dir> 指定目录、--pack-name=<name> 指定世界名）后退出
//   --extract-terrain=<world>  R2.3 旧世界包 TERRAIN 段抽取为地形资产（默认
//                  assets/terrains/<世界名>；--extract-name / --extract-out 可选）后退出
//   --import-heightmap=<png>  M17.4 16bit 灰度高度图导入为世界（默认输出
//                  assets/worlds/<name>；--import-name / --import-out / --import-layer0 /
//                  --import-layer1 / --import-height-scale 可选）后退出
//   --selftest[=world]  M16.1 世界数据地基无头自测（WorldLayout / WorldIndex / CellPackage /
//                  ENTITIES 片段往返）
//   --selftest=terrain  M16.3 地形 patch 切分/TERRAIN 段编解码/世界生成无头自测
//   --selftest=stream   M16.2 流送核心无头自测（StreamScheduler / CellIO / WorldHost）
//   --selftest=edit     M16.4 世界编辑无头自测（打包 / 脏 cell 回写 / 重建重挂 / pin）
//   --selftest=r2       R2 地形组件化无头自测（Terrain 组件/资产层/组件模式系统/打包/迁移/平移）
//   --selftest=ui       P3 UI 改进无头自测（相机射线/统一命中/世界 UI 交互/SS-Camera/创建入口）
//   --selftest=script   S1 脚本系统接缝无头自测（ScriptComponent 序列化 / ScriptSystem 空宿主 / 函数表骨架）
//   --selftest=all      依次跑 world / terrain / stream / edit / r2 / ui / script 七组自测
//                  自测均不建窗，打印结果后以 0/1 退出
//   --version      打印 "GSEngineEditor <commit7>" 后退出（不建窗、不初始化日志；供管理器版本检测）
//
// 注意：
//   - 不挂 ConsoleLayer（F1 会与 ImGui 抢键，且控制台走引擎自己的文本管线）；
//     命令输入在编辑器的控制台面板（ConsolePanel）。
//   - 不使用 virtualWidth/virtualHeight：编辑器要按窗口实际像素画界面。

#include <charconv>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#ifdef CreateWindow
#undef CreateWindow
#endif
#include <shellapi.h>
#pragma comment(lib, "Shell32.lib")
#endif

#include "app/Application.h"
#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "editor/EditorLayer.h"
#include "editor/core/HeightmapImport.h"
#include "editor/core/ProjectMode.h"
#include "editor/core/RenderCheck.h"
#include "editor/core/ScriptSelfTest.h"
#include "editor/core/StreamSelfTest.h"
#include "editor/core/TerrainSelfTest.h"
#include "editor/core/TerrainR2SelfTest.h"
#include "editor/core/TerrainSceneTools.h"
#include "editor/core/UiSelfTest.h"
#include "editor/core/WorldEditSelfTest.h"
#include "editor/core/WorldFileService.h"
#include "editor/core/WorldGen.h"
#include "editor/core/WorldSelfTest.h"
#include "editor/ui/ConsolePanel.h"
#include "platform/Console.h"
#include "platform/FileSystem.h"
#include "render/GraphicsApi.h"
#include "scripting/ScriptComponent.h"
#include "scripting/ScriptHostFactory.h"
#include "scripting/ScriptSystem.h"

// 编辑器自报版本：构建时由 export_sdk.ps1 注入 GS_ENGINE_COMMIT=<commit7>（MSBuild 走
// /p:GsEngineCommit=，script 通道走 --define）；未注入时回落 dev。宏值是裸 token（如 8ab86e5），
// 用两段 stringize 展开成字符串字面量。
#ifndef GS_ENGINE_COMMIT
#define GS_ENGINE_COMMIT dev
#endif
#define GS_DETAIL_STRINGIFY_(x) #x
#define GS_DETAIL_STRINGIFY(x) GS_DETAIL_STRINGIFY_(x)

namespace {

// 取 UTF-8 命令行参数：CRT 的窄字符 argv 按系统 ANSI 代码页（中文 Windows 为 GBK）转码，
// 项目路径含非 ASCII 字符（中文、— 等）时会变成 GBK 字节，下游一律按 UTF-8 解析就找不到目录。
// Windows 侧直接取 UTF-16 命令行并转 UTF-8，保证从第一行起路径就是 UTF-8。
std::vector<std::string> CollectUtf8Args(int argc, char** argv) {
#if defined(_WIN32)
    int wideCount = 0;
    LPWSTR* wideArgs = CommandLineToArgvW(GetCommandLineW(), &wideCount);
    if (wideArgs != nullptr) {
        std::vector<std::string> args;
        args.reserve(static_cast<std::size_t>(wideCount));
        for (int i = 0; i < wideCount; ++i) {
            const std::wstring_view wide = wideArgs[i];
            const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                                   static_cast<int>(wide.size()), nullptr, 0,
                                                   nullptr, nullptr);
            std::string arg;
            if (length > 0) {
                arg.resize(static_cast<std::size_t>(length), '\0');
                WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                    arg.data(), length, nullptr, nullptr);
            }
            args.push_back(std::move(arg));
        }
        LocalFree(wideArgs);
        return args;
    }
#endif
    return std::vector<std::string>(argv, argv + argc);
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args = CollectUtf8Args(argc, argv);
    // 必须早于任何日志输出：否则建窗前的日志会按系统代码页（GBK）解码。
    gs::EnableUtf8Console();
    // --version：自报版本后直接退出（在日志初始化之前，避免向 stdout 混入日志行）。
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--version") {
            std::printf("GSEngineEditor %s\n", GS_DETAIL_STRINGIFY(GS_ENGINE_COMMIT));
            return 0;
        }
    }
    gs::Log::Init();
    // 尽早安装控制台日志接收器：Application 初始化与图形后端启动日志都能进面板。
    gs::editor::ConsolePanel::InstallLogCapture();

    std::string sceneToOpen;
    std::string worldToOpen;
    std::string rawProjectPath;
    bool hasFixedDt = false;
    double fixedDt = 1.0 / 60.0;
    bool hasMaxFixedSteps = false;
    int maxFixedSteps = 5;
    // M16.0 帧哈希模式参数（--rendercheck 非空才启用）
    gs::editor::RenderCheckOptions renderCheck;
    // M16 无头自测分组（空 = 未启用；支持 world / terrain / stream / all）
    std::string selfTestGroup;
    // M16.3 世界生成工具（--gen-world）
    bool generateWorld = false;
    std::string generateWorldOut;
    std::string generateSource = "scenes/demo_lighting.scene";
    // M16.4 场景打包为世界（--pack-world）
    std::string packWorldScene;
    std::string packWorldOut;
    std::string packWorldName;
    // R2.3 旧世界包地形资产抽取（--extract-terrain）
    std::string extractTerrainWorld;
    std::string extractTerrainOut;
    std::string extractTerrainName;
    // M17.4 高度图导入为世界（--import-heightmap）
    std::string importHeightmap;
    std::string importWorldName;
    std::string importOut;
    std::string importLayer0;
    std::string importLayer1;
    float importHeightScale = 16.0f;
    gs::GraphicsApi requestedApi = gs::GraphicsApi::OpenGL; // 默认 GL（不传 --api 行为不变）
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        constexpr std::string_view kApiPrefix = "--api=";
        constexpr std::string_view kOpenPrefix = "--open=";
        constexpr std::string_view kWorldPrefix = "--world=";
        constexpr std::string_view kProjectPrefix = "--project=";
        constexpr std::string_view kFixedDtPrefix = "--fixeddt=";
        constexpr std::string_view kMaxStepsPrefix = "--maxfixedsteps=";
        constexpr std::string_view kRenderCheckPrefix = "--rendercheck=";
        constexpr std::string_view kFramePrefix = "--frame=";
        constexpr std::string_view kSizePrefix = "--size=";
        constexpr std::string_view kViewPrefix = "--view=";
        constexpr std::string_view kOutPrefix = "--out=";
        constexpr std::string_view kSelfTestPrefix = "--selftest=";
        constexpr std::string_view kRenderCheckWorldPrefix = "--rendercheck-world=";
        constexpr std::string_view kWorldWalkPrefix = "--worldwalk=";
        constexpr std::string_view kWalkOutPrefix = "--walk-out=";
        constexpr std::string_view kWalkIntervalPrefix = "--walk-interval=";
        constexpr std::string_view kGenWorldPrefix = "--gen-world=";
        constexpr std::string_view kGenSourcePrefix = "--gen-source=";
        constexpr std::string_view kPackWorldPrefix = "--pack-world=";
        constexpr std::string_view kPackOutPrefix = "--pack-out=";
        constexpr std::string_view kPackNamePrefix = "--pack-name=";
        constexpr std::string_view kExtractTerrainPrefix = "--extract-terrain=";
        constexpr std::string_view kExtractNamePrefix = "--extract-name=";
        constexpr std::string_view kExtractOutPrefix = "--extract-out=";
        constexpr std::string_view kImportHeightmapPrefix = "--import-heightmap=";
        constexpr std::string_view kImportNamePrefix = "--import-name=";
        constexpr std::string_view kImportOutPrefix = "--import-out=";
        constexpr std::string_view kImportLayer0Prefix = "--import-layer0=";
        constexpr std::string_view kImportLayer1Prefix = "--import-layer1=";
        constexpr std::string_view kImportHeightScalePrefix = "--import-height-scale=";
        constexpr std::string_view kLodScenePrefix = "--lod-scene=";

        if (arg.starts_with(kApiPrefix)) {
            const std::string_view value = arg.substr(kApiPrefix.size());
            if (value == "opengl" || value == "gl") {
                requestedApi = gs::GraphicsApi::OpenGL;
            } else if (value == "vulkan" || value == "vk") {
                requestedApi = gs::GraphicsApi::Vulkan;
            } else if (value == "auto") {
                requestedApi = gs::GraphicsApi::Auto;
            } else {
                GS_LOG_WARN("无法识别的 --api={}（支持 gl/vulkan/auto），回退 OpenGL",
                            std::string{value});
                requestedApi = gs::GraphicsApi::OpenGL;
            }
        } else if (arg.starts_with(kOpenPrefix)) {
            sceneToOpen = std::string{arg.substr(kOpenPrefix.size())};
        } else if (arg.starts_with(kWorldPrefix)) {
            worldToOpen = std::string{arg.substr(kWorldPrefix.size())};
        } else if (arg.starts_with(kProjectPrefix)) {
            rawProjectPath = std::string{arg.substr(kProjectPrefix.size())};
        } else if (arg.starts_with(kFixedDtPrefix)) {
            const std::string_view value = arg.substr(kFixedDtPrefix.size());
            double parsed = 0.0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (result.ec == std::errc{} && result.ptr == value.data() + value.size()) {
                fixedDt = parsed;
                hasFixedDt = true;
            } else {
                GS_LOG_WARN("无法解析 --fixeddt 参数: {}（应为秒数，如 0.0166667）", arg);
            }
        } else if (arg.starts_with(kMaxStepsPrefix)) {
            const std::string_view value = arg.substr(kMaxStepsPrefix.size());
            int parsed = 0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (result.ec == std::errc{} && result.ptr == value.data() + value.size()) {
                maxFixedSteps = parsed;
                hasMaxFixedSteps = true;
            } else {
                GS_LOG_WARN("无法解析 --maxfixedsteps 参数: {}（应为整数）", arg);
            }
        } else if (arg.starts_with(kRenderCheckPrefix)) {
            renderCheck.scenePath = std::string{arg.substr(kRenderCheckPrefix.size())};
        } else if (arg.starts_with(kFramePrefix)) {
            const std::string_view value = arg.substr(kFramePrefix.size());
            int parsed = 0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (result.ec == std::errc{} && result.ptr == value.data() + value.size() &&
                parsed >= 1) {
                renderCheck.frame = parsed;
            } else {
                GS_LOG_WARN("无法解析 --frame={}（应为 ≥1 的整数），保持默认 {}", std::string{value},
                            renderCheck.frame);
            }
        } else if (arg.starts_with(kSizePrefix)) {
            const std::string_view value = arg.substr(kSizePrefix.size());
            const std::size_t sep = value.find_first_of("xX");
            int width = 0;
            int height = 0;
            bool ok = false;
            if (sep != std::string_view::npos) {
                const std::string_view wText = value.substr(0, sep);
                const std::string_view hText = value.substr(sep + 1);
                const auto rw =
                    std::from_chars(wText.data(), wText.data() + wText.size(), width);
                const auto rh =
                    std::from_chars(hText.data(), hText.data() + hText.size(), height);
                ok = rw.ec == std::errc{} && rw.ptr == wText.data() + wText.size() &&
                     rh.ec == std::errc{} && rh.ptr == hText.data() + hText.size() &&
                     width > 0 && height > 0 && width <= 8192 && height <= 8192;
            }
            if (ok) {
                renderCheck.width = width;
                renderCheck.height = height;
            } else {
                GS_LOG_WARN("无法解析 --size={}（应为 WxH，如 1280x720），保持默认 {}x{}",
                            std::string{value}, renderCheck.width, renderCheck.height);
            }
        } else if (arg.starts_with(kViewPrefix)) {
            renderCheck.view = std::string{arg.substr(kViewPrefix.size())};
        } else if (arg.starts_with(kOutPrefix)) {
            renderCheck.outputPath = std::string{arg.substr(kOutPrefix.size())};
        } else if (arg == "--selftest") {
            selfTestGroup = "world";
        } else if (arg.starts_with(kSelfTestPrefix)) {
            selfTestGroup = std::string{arg.substr(kSelfTestPrefix.size())};
        } else if (arg.starts_with(kRenderCheckWorldPrefix)) {
            renderCheck.worldPath = std::string{arg.substr(kRenderCheckWorldPrefix.size())};
        } else if (arg == "--lod0") {
            renderCheck.forceTerrainLod0 = true;
        } else if (arg.starts_with(kLodScenePrefix)) {
            renderCheck.lodScene = std::string{arg.substr(kLodScenePrefix.size())};
        } else if (arg == "--worldwalk") {
            renderCheck.walkSeconds = 60.0f;
        } else if (arg.starts_with(kWorldWalkPrefix)) {
            const std::string_view value = arg.substr(kWorldWalkPrefix.size());
            float parsed = 0.0f;
            const auto result =
                std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (result.ec == std::errc{} && result.ptr == value.data() + value.size() &&
                parsed > 0.0f && parsed <= 3600.0f) {
                renderCheck.walkSeconds = parsed;
            } else {
                GS_LOG_WARN("无法解析 {}（应为 0<秒<=3600），保持默认 60", arg);
                renderCheck.walkSeconds = 60.0f;
            }
        } else if (arg.starts_with(kWalkOutPrefix)) {
            renderCheck.walkOutDir = std::string{arg.substr(kWalkOutPrefix.size())};
        } else if (arg.starts_with(kWalkIntervalPrefix)) {
            const std::string_view value = arg.substr(kWalkIntervalPrefix.size());
            float parsed = 0.0f;
            const auto result =
                std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (result.ec == std::errc{} && result.ptr == value.data() + value.size() &&
                parsed > 0.0f) {
                renderCheck.walkInterval = parsed;
            } else {
                GS_LOG_WARN("无法解析 {}（应为正秒数），保持默认 {}", arg,
                            renderCheck.walkInterval);
            }
        } else if (arg == "--gen-world") {
            generateWorld = true;
        } else if (arg.starts_with(kGenWorldPrefix)) {
            generateWorld = true;
            generateWorldOut = std::string{arg.substr(kGenWorldPrefix.size())};
        } else if (arg.starts_with(kGenSourcePrefix)) {
            generateSource = std::string{arg.substr(kGenSourcePrefix.size())};
        } else if (arg.starts_with(kPackWorldPrefix)) {
            packWorldScene = std::string{arg.substr(kPackWorldPrefix.size())};
        } else if (arg.starts_with(kPackOutPrefix)) {
            packWorldOut = std::string{arg.substr(kPackOutPrefix.size())};
        } else if (arg.starts_with(kPackNamePrefix)) {
            packWorldName = std::string{arg.substr(kPackNamePrefix.size())};
        } else if (arg.starts_with(kExtractTerrainPrefix)) {
            extractTerrainWorld = std::string{arg.substr(kExtractTerrainPrefix.size())};
        } else if (arg.starts_with(kExtractNamePrefix)) {
            extractTerrainName = std::string{arg.substr(kExtractNamePrefix.size())};
        } else if (arg.starts_with(kExtractOutPrefix)) {
            extractTerrainOut = std::string{arg.substr(kExtractOutPrefix.size())};
        } else if (arg.starts_with(kImportHeightmapPrefix)) {
            importHeightmap = std::string{arg.substr(kImportHeightmapPrefix.size())};
        } else if (arg.starts_with(kImportNamePrefix)) {
            importWorldName = std::string{arg.substr(kImportNamePrefix.size())};
        } else if (arg.starts_with(kImportOutPrefix)) {
            importOut = std::string{arg.substr(kImportOutPrefix.size())};
        } else if (arg.starts_with(kImportLayer0Prefix)) {
            importLayer0 = std::string{arg.substr(kImportLayer0Prefix.size())};
        } else if (arg.starts_with(kImportLayer1Prefix)) {
            importLayer1 = std::string{arg.substr(kImportLayer1Prefix.size())};
        } else if (arg.starts_with(kImportHeightScalePrefix)) {
            const std::string_view value = arg.substr(kImportHeightScalePrefix.size());
            float parsed = 0.0f;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (result.ec == std::errc{} && result.ptr == value.data() + value.size() &&
                parsed > 0.0f && parsed <= 1024.0f) {
                importHeightScale = parsed;
            } else {
                GS_LOG_WARN("无法解析 --import-height-scale={}，保持默认 16", std::string{value});
            }
        }
    }

    // M16.4 场景打包为世界：无头写盘后退出（不建窗、不初始化图形后端）。
    if (!packWorldScene.empty()) {
        const std::string worldName = packWorldName.empty()
                                          ? gs::editor::DefaultWorldNameFromScene(packWorldScene)
                                          : packWorldName;
        std::string outDir = packWorldOut;
        if (outDir.empty()) {
            outDir = gs::AssetPaths::PathOf("worlds/" + worldName);
        }
        if (outDir.empty()) {
            GS_LOG_ERROR("世界打包失败: 无法解析默认输出目录（assets 根不可用，可用 --pack-out=<dir>）");
            gs::Log::Shutdown();
            return 1;
        }
        gs::editor::WorldPackStats stats;
        std::string error;
        const bool ok = gs::editor::PackSceneFileToWorld(packWorldScene, worldName, outDir, &stats,
                                                         &error, /*requireTerrain=*/false);
        gs::Log::Shutdown();
        return ok ? 0 : 1;
    }

    // R2.3 旧世界包地形抽取：无头写盘后退出。
    if (!extractTerrainWorld.empty()) {
        std::string resolveError;
        const std::string worldPath =
            gs::editor::ResolveWorldPath(extractTerrainWorld, &resolveError);
        if (worldPath.empty()) {
            GS_LOG_ERROR("地形抽取失败: {}", resolveError.empty() ? extractTerrainWorld
                                                                   : resolveError);
            gs::Log::Shutdown();
            return 1;
        }
        std::string name = extractTerrainName.empty()
                               ? gs::editor::DefaultWorldNameFromScene(worldPath)
                               : extractTerrainName;
        const std::string outDir =
            extractTerrainOut.empty() ? ("terrains/" + name) : extractTerrainOut;
        gs::editor::TerrainMigrationResult migration;
        std::string error;
        const bool ok = gs::editor::ExtractWorldTerrainAsset(worldPath, name, outDir, &migration,
                                                             &error);
        if (ok) {
            GS_LOG_INFO("地形抽取完成: {} → {}（{} tile，{}）", worldPath, outDir,
                        migration.tiles,
                        migration.assetExisted ? std::string{"复用已有资产"}
                                               : (migration.tiles > 0 ? std::string{"新写入"}
                                                                      : std::string{"无 TERRAIN 段"}));
        } else {
            GS_LOG_ERROR("地形抽取失败: {}", error);
        }
        gs::Log::Shutdown();
        return ok ? 0 : 1;
    }

    // M17.4 高度图导入：无头写盘后退出（不建窗、不初始化图形后端）。
    if (!importHeightmap.empty()) {
        const std::string worldName =
            importWorldName.empty() ? std::string{"heightmap_world"} : importWorldName;
        std::string outDir = importOut;
        if (outDir.empty()) {
            outDir = gs::AssetPaths::PathOf("worlds/" + worldName);
        }
        if (outDir.empty()) {
            GS_LOG_ERROR("高度图导入失败: 无法解析默认输出目录（assets 根不可用，可用 --import-out=<dir>）");
            gs::Log::Shutdown();
            return 1;
        }
        gs::editor::HeightmapImportOptions options;
        options.heightScale = importHeightScale;
        options.baseHeight = -importHeightScale * 0.5f;
        options.layerTexturePaths[0] = importLayer0;
        options.layerTexturePaths[1] = importLayer1;
        options.centerOrigin = true;
        gs::editor::HeightmapImportStats stats;
        std::string error;
        const bool ok = gs::editor::GenerateWorldFromHeightmap(importHeightmap, worldName, outDir,
                                                               options, &stats, &error);
        if (!ok) {
            GS_LOG_ERROR("高度图导入失败: {}", error.empty() ? std::string{"未知错误"} : error);
        }
        gs::Log::Shutdown();
        return ok ? 0 : 1;
    }

    // M16.3 世界生成工具：无头写盘后退出（不建窗、不初始化图形后端）。
    if (generateWorld) {
        std::string outDir = generateWorldOut;
        if (outDir.empty()) {
            outDir = gs::AssetPaths::PathOf("worlds/world_demo");
        }
        if (outDir.empty()) {
            GS_LOG_ERROR("世界生成失败: 无法解析默认输出目录（assets 根不可用，可用 --gen-world=<dir>）");
            gs::Log::Shutdown();
            return 1;
        }
        gs::editor::WorldGenStats stats;
        std::string error;
        const bool ok =
            gs::editor::GenerateWorldDemo(generateSource, outDir, &stats, &error);
        gs::Log::Shutdown();
        return ok ? 0 : 1;
    }
    // --worldwalk 缺省世界：world_demo。
    if (renderCheck.walkSeconds > 0.0f && renderCheck.worldPath.empty()) {
        renderCheck.worldPath = "worlds/world_demo/world_demo.world";
    }

    // M16 无头自测：不建窗、不初始化图形后端，跑完以 0/1 退出。
    if (!selfTestGroup.empty()) {
        if (selfTestGroup != "world" && selfTestGroup != "terrain" &&
            selfTestGroup != "stream" && selfTestGroup != "edit" &&
            selfTestGroup != "r2" && selfTestGroup != "ui" &&
            selfTestGroup != "script" && selfTestGroup != "all") {
            GS_LOG_ERROR("未知的 --selftest 分组: {}（可用: world / terrain / stream / edit / r2 / ui / script / all）",
                         selfTestGroup);
            gs::Log::Shutdown();
            return 1;
        }
        int failures = 0;
        if (selfTestGroup == "world" || selfTestGroup == "all") {
            failures += gs::editor::RunWorldSelfTest();
        }
        if (selfTestGroup == "terrain" || selfTestGroup == "all") {
            failures += gs::editor::RunTerrainSelfTest();
        }
        if (selfTestGroup == "stream" || selfTestGroup == "all") {
            failures += gs::editor::RunStreamSelfTest();
        }
        if (selfTestGroup == "edit" || selfTestGroup == "all") {
            failures += gs::editor::RunWorldEditSelfTest();
        }
        if (selfTestGroup == "r2" || selfTestGroup == "all") {
            failures += gs::editor::RunTerrainR2SelfTest();
        }
        if (selfTestGroup == "ui" || selfTestGroup == "all") {
            failures += gs::editor::RunUiSelfTest();
        }
        if (selfTestGroup == "script" || selfTestGroup == "all") {
            failures += gs::editor::RunScriptSelfTest();
        }
        gs::Log::Shutdown();
        return failures == 0 ? 0 : 1;
    }

    // M4 项目模式：必须在创建 Application 之前完成（AssetPaths 首次解析会读 GS_ASSETS，
    // 且 Application 初始化阶段就会打「资源根目录」日志）。
    gs::editor::EditorProjectMode projectMode;
    if (!rawProjectPath.empty()) {
        projectMode = gs::editor::ResolveProjectMode(rawProjectPath);
        if (!projectMode.active) {
            GS_LOG_WARN("编辑器: --project={} 未生效（{}），按传统模式启动",
                        rawProjectPath, projectMode.error);
        } else {
            if (!gs::editor::ApplyProjectModeEnvironment(projectMode)) {
                GS_LOG_WARN("编辑器: 设置 GS_ASSETS 环境变量失败，资源根可能回退自动探测");
            }
            if (!gs::editor::EnsureProjectStateDir(projectMode)) {
                GS_LOG_WARN("编辑器: 项目状态目录不可用，editor.settings.json/imgui.ini 回退 exe 同目录");
            }
            GS_LOG_INFO("编辑器项目模式: 项目={}（{}） | 资源根={} | 状态目录={}", projectMode.projectName,
                        projectMode.projectDir, projectMode.assetsDir,
                        projectMode.stateDir.empty() ? std::string{"(exe 同目录)"}
                                                     : projectMode.stateDir);
        }
    }

    // S2：脚本宿主（进程内 .NET 运行时）。初始化失败只记 ERROR 并禁用脚本模块，不拖死编辑器。
    // rendercheck/worldwalk 等无头渲染回归不加载宿主，避免影响帧哈希与耗时。
    std::unique_ptr<gs::IScriptHost> scriptHost;
    const bool scriptHostEnabled = renderCheck.scenePath.empty() && renderCheck.worldPath.empty() &&
                                   renderCheck.walkSeconds <= 0.0f;
    if (scriptHostEnabled) {
        scriptHost = gs::CreateDefaultScriptHost();
        if (scriptHost != nullptr && scriptHost->Initialize()) {
            // S4.2：项目模式下优先装载项目脚本构建产物（<project>/build/<Config>/Scripts.dll）。
            if (projectMode.active) {
#if defined(_DEBUG)
                const char* cfg = "Debug";
#else
                const char* cfg = "Release";
#endif
                const std::vector<std::string> candidates = {
                    projectMode.projectDir + "/build/" + cfg + "/Scripts.dll",
                    projectMode.projectDir + "/build/Release/Scripts.dll",
                    projectMode.projectDir + "/build/Debug/Scripts.dll",
                };
                // 装载独立副本（<project>/.editor/ScriptsLoaded.dll）：避免编辑器锁住
                // build/<Config>/Scripts.dll 导致后续 dotnet build 复制产物失败（MSB3027）。
                auto toWide = [](const std::string& utf8) {
                    std::wstring wide;
                    if (utf8.empty()) {
                        return wide;
                    }
                    const int length = MultiByteToWideChar(
                        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
                    if (length <= 0) {
                        return wide;
                    }
                    wide.resize(static_cast<std::size_t>(length));
                    MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                        static_cast<int>(utf8.size()), wide.data(), length);
                    return wide;
                };
                const std::string stageDir =
                    projectMode.stateDir.empty() ? projectMode.projectDir + "/.editor"
                                                 : projectMode.stateDir;
                for (const std::string& candidate : candidates) {
                    if (!gs::FileSystem::Exists(candidate)) {
                        continue;
                    }
                    std::string loadPath = candidate;
                    const std::string staged = stageDir + "/ScriptsLoaded.dll";
                    if (CopyFileW(toWide(candidate).c_str(), toWide(staged).c_str(), FALSE) != 0) {
                        loadPath = staged;
                    }
                    if (scriptHost->LoadScriptAssembly(loadPath)) {
                        GS_LOG_INFO("编辑器: 已装载项目脚本程序集 {}（独立副本 {}）", candidate,
                                    loadPath);
                    }
                    break;
                }
            }
            const std::vector<std::string> types = scriptHost->ScanTypes();
            for (const std::string& typeName : types) {
                (void)gs::ScriptComponent::RegisterSerializationType(typeName);
            }
            gs::ScriptSystem::Instance().SetHost(scriptHost.get());
            if (!types.empty()) {
                GS_LOG_INFO("编辑器: 脚本宿主已接线，已注册 {} 个脚本类", types.size());
            }
        } else {
            scriptHost.reset();
        }
    }

    int exitCode = 0;
    {
        gs::AppConfig config{
            .width = 1600,
            .height = 900,
            .title = "GSEngine Editor",
            .virtualWidth = 0,
            .virtualHeight = 0,
            .depthBuffer = false,
            .api = requestedApi,
        };
        if (hasFixedDt) {
            config.fixedDt = fixedDt;
        }
        if (hasMaxFixedSteps) {
            config.maxFixedSteps = maxFixedSteps;
        }

        gs::Application app(config);
        if (!app.IsValid()) {
            GS_LOG_ERROR("编辑器: Application 初始化失败，退出");
            exitCode = 1;
        } else {
            app.PushLayer(std::make_unique<gs::editor::EditorLayer>(
                std::move(sceneToOpen), std::move(projectMode), std::move(renderCheck),
                std::move(worldToOpen)));
            app.Run();
        }
    }

    gs::ScriptSystem::Instance().SetHost(nullptr);
    if (scriptHost != nullptr) {
        scriptHost->Shutdown();
        scriptHost.reset();
    }

    gs::Log::Shutdown();
    return exitCode;
}

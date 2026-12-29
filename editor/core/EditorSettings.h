#pragma once

#include <string>

#include "foundation/World/StreamScheduler.h"

namespace gs::editor {

// 编辑器应用状态（M4.4 持久化）：写到 exe 同目录的 editor.settings.json。
// 与 imgui.ini 分工：imgui.ini 记停靠布局/窗口几何；这里记「跟工程运行状态有关」的东西。
//
// 字段：
//   lastScene  上次打开/保存的场景路径（相对 assets/ 或绝对路径；空串 = 无）
//   camera     场景视图相机 {pos:[x,y], zoom}
//   openPanels 面板/窗口的可见性（视图菜单五项 + 世界/地形面板 + 设置菜单的渲染设置浮窗）
//   terrain    M17.6 地形笔刷参数（地形面板可调）
//   world      M16.5 世界流送参数（世界面板可调，打开世界时传给 WorldHost）
//
// 读取失败/文件不存在都返回默认值，不崩、不阻断启动；写入失败只记 WARN。
struct EditorSettings {
    std::string lastScene;

    bool hasCamera = false;
    float cameraX = 0.0f;
    float cameraY = 0.0f;
    float cameraZoom = 1.0f;

    bool showHierarchy = true;
    bool showInspector = true;
    bool showSceneView = true;
    bool showProject = true;
    bool showConsole = true;
    bool showRenderSettings = false; // M15.6 修订：渲染设置浮窗（设置 → 渲染设置）
    bool showWorld = false;          // M16.5：世界面板（视图 → 世界；进入世界模式自动打开）
    bool showTerrain = false;        // M17.3：地形面板（视图 → 地形；进入世界模式自动打开）

    // M15.3 阴影（「设置 → 渲染设置」浮窗可调，JSON 段 "shadows"）
    float shadowMaxDistance = 40.0f;
    float shadowSplitLambda = 0.75f;
    float shadowBlendFraction = 0.10f;
    float shadowDepthBias = 0.0012f;
    float shadowSlopeBias = 0.0025f;
    float shadowNormalBias = 0.02f;
    bool shadowDebugView = false;
    bool shadowCascadeView = false;

    // M15.5 后处理链（「设置 → 渲染设置」浮窗可调，JSON 段 "post"）
    bool postEnabled = false;            // 总开关：默认关 = 旧 LDR 直渲染路径
    int postMsaa = 1;                    // 1 / 2 / 4
    bool postBloomEnabled = true;
    float postBloomThreshold = 1.0f;
    float postBloomSoftKnee = 0.5f;
    float postBloomIntensity = 0.5f;
    bool postTonemapEnabled = true;
    float postExposure = 1.0f;           // 无 AmbientLight 时的曝光兜底（有则取组件 exposure）
    bool postGradingEnabled = true;
    float postLift[3] = {0.0f, 0.0f, 0.0f};
    float postGamma[3] = {1.0f, 1.0f, 1.0f};
    float postGain[3] = {1.0f, 1.0f, 1.0f};
    float postVignetteIntensity = 0.0f;
    float postVignetteSoftness = 0.5f;
    bool postFxaaEnabled = true;
    float postFxaaEdgeThreshold = 0.125f;

    // M15.6 渲染调试视图档位（RenderDebugView 整数值 0..5，越界回落 0=Lit；JSON 段 "render"）
    int renderDebugView = 0;

    // R2 验收修复：编辑器场景视图相机参数（「设置 → 渲染设置 → 场景视图相机」可调；
    // JSON 段 "sceneCamera"；默认值 60/0.1/100/200 与历史一致）。
    float sceneCameraFov = 60.0f;            // 20..120°
    float sceneCameraNear = 0.1f;            // 0.01..5 m
    float sceneCameraFar = 100.0f;           // 50..5000 m
    float sceneCameraOrbitMaxDistance = 200.0f; // 10..2000 m

    // M17.6 地形笔刷参数（地形面板可调；JSON 段 "terrain"；默认值与 TerrainEditConfig 一致）
    int terrainBrush = 0;                 // BrushType 0..4（Raise/Lower/Smooth/Flatten/PaintLayer）
    float terrainRadius = 4.0f;           // 0.25..32 m
    float terrainStrength = 4.0f;         // 0.05..100
    float terrainFlattenHeight = 0.0f;    // 压平目标高度（米）
    bool terrainFlattenUseSampledHeight = true;
    int terrainLayerIndex = 0;            // PaintLayer 目标层 0..3

    // M16.5 世界流送参数（世界面板可调；JSON 段 "world"；默认值与 gs::StreamConfig 一致）
    int worldLoadRadius = 3;            // 0..16
    int worldUnloadRadius = 4;          // 0..24，且 ≥ worldLoadRadius
    float worldUnloadDelaySec = 1.5f;   // 0..10 s
    int worldEntitiesPerFrame = 256;    // 1..4096
    int worldGpuResourcesPerFrame = 64; // 1..1024
    int worldPackagesPerFrame = 8;      // 1..64

    [[nodiscard]] gs::StreamConfig ToStreamConfig() const;
    void SetStreamConfig(const gs::StreamConfig& config);

    // 从 path 读取；文件不存在 → 默认值（静默）；解析失败 → 默认值 + WARN。
    [[nodiscard]] static EditorSettings Load(const std::string& path);

    // 写回 path（UTF-8，缩进 JSON）。失败记 WARN 并返回 false。
    [[nodiscard]] bool Save(const std::string& path) const;
};

} // namespace gs::editor

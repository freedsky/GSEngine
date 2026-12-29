#include "editor/core/EditorSettings.h"

#include <algorithm>
#include <cmath>
#include <string>

#include <nlohmann/json.hpp>

#include "core/Log.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

// nlohmann 解析/读取都走不抛异常的写法：工程禁用异常（异常路径会 abort）。
bool ReadBool(const nlohmann::json& json, const char* key, bool fallback) {
    if (!json.is_object()) {
        return fallback;
    }
    const auto it = json.find(key);
    if (it == json.end() || !it->is_boolean()) {
        return fallback;
    }
    return it->get<bool>();
}

float ReadFloat(const nlohmann::json& json, const char* key, float fallback) {
    if (!json.is_object()) {
        return fallback;
    }
    const auto it = json.find(key);
    if (it == json.end() || !it->is_number()) {
        return fallback;
    }
    return it->get<float>();
}

} // namespace

EditorSettings EditorSettings::Load(const std::string& path) {
    EditorSettings settings;

    // 首次运行（或删掉设置文件后）没有文件是正常情况：先 Exists 再读，
    // 避免 FileSystem::ReadText 对"文件不存在"打一条 ERROR 误导用户（M4.5）。
    if (!gs::FileSystem::Exists(path)) {
        return settings;
    }
    const auto text = gs::FileSystem::ReadText(path);
    if (!text) {
        return settings;
    }

    const nlohmann::json root = nlohmann::json::parse(*text, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) {
        GS_LOG_WARN("编辑器设置文件解析失败，使用默认设置: {}", path);
        return settings;
    }

    if (const auto it = root.find("lastScene"); it != root.end() && it->is_string()) {
        settings.lastScene = it->get<std::string>();
    }

    if (const auto it = root.find("camera"); it != root.end() && it->is_object()) {
        const nlohmann::json& camera = *it;
        settings.cameraX = ReadFloat(camera, "x", 0.0f);
        settings.cameraY = ReadFloat(camera, "y", 0.0f);
        settings.cameraZoom = ReadFloat(camera, "zoom", 1.0f);
        if (settings.cameraZoom < 0.01f || settings.cameraZoom > 64.0f) {
            settings.cameraZoom = 1.0f;
        }
        settings.hasCamera = true;
    }

    if (const auto it = root.find("openPanels"); it != root.end() && it->is_object()) {
        const nlohmann::json& panels = *it;
        settings.showHierarchy = ReadBool(panels, "hierarchy", true);
        settings.showInspector = ReadBool(panels, "inspector", true);
        settings.showSceneView = ReadBool(panels, "sceneView", true);
        settings.showProject = ReadBool(panels, "project", true);
        settings.showConsole = ReadBool(panels, "console", true);
        settings.showRenderSettings = ReadBool(panels, "renderSettings", false);
        settings.showWorld = ReadBool(panels, "world", false);
        settings.showTerrain = ReadBool(panels, "terrain", false);
    }

    if (const auto it = root.find("sceneCamera"); it != root.end() && it->is_object()) {
        const nlohmann::json& cam = *it;
        settings.sceneCameraFov =
            std::clamp(ReadFloat(cam, "fov", 60.0f), 20.0f, 120.0f);
        settings.sceneCameraNear =
            std::clamp(ReadFloat(cam, "near", 0.1f), 0.01f, 5.0f);
        settings.sceneCameraFar =
            std::clamp(ReadFloat(cam, "far", 100.0f), 50.0f, 5000.0f);
        if (settings.sceneCameraFar <= settings.sceneCameraNear + 1.0f) {
            settings.sceneCameraFar = settings.sceneCameraNear + 1.0f;
        }
        settings.sceneCameraOrbitMaxDistance =
            std::clamp(ReadFloat(cam, "orbitMaxDistance", 200.0f), 10.0f, 2000.0f);
    }

    if (const auto it = root.find("terrain"); it != root.end() && it->is_object()) {
        const nlohmann::json& terrain = *it;
        const float brush = ReadFloat(terrain, "brush", 0.0f);
        settings.terrainBrush =
            (std::isfinite(brush) && brush >= 0.0f && brush <= 4.0f)
                ? static_cast<int>(brush)
                : 0;
        float radius = ReadFloat(terrain, "radius", 4.0f);
        settings.terrainRadius =
            std::isfinite(radius) ? std::clamp(radius, 0.25f, 32.0f) : 4.0f;
        float strength = ReadFloat(terrain, "strength", 4.0f);
        settings.terrainStrength =
            std::isfinite(strength) ? std::clamp(strength, 0.05f, 100.0f) : 4.0f;
        float flattenHeight = ReadFloat(terrain, "flattenHeight", 0.0f);
        settings.terrainFlattenHeight = std::isfinite(flattenHeight) ? flattenHeight : 0.0f;
        settings.terrainFlattenUseSampledHeight =
            ReadBool(terrain, "flattenUseSampledHeight", true);
        const float layer = ReadFloat(terrain, "layerIndex", 0.0f);
        settings.terrainLayerIndex =
            std::isfinite(layer) ? std::clamp(static_cast<int>(std::clamp(layer, 0.0f, 3.0f)), 0, 3) : 0;
    }

    if (const auto it = root.find("world"); it != root.end() && it->is_object()) {
        const nlohmann::json& world = *it;
        // 越界值钳制（与开源调度器 SetConfig 同口径：unload ≥ load 形成迟滞带、预算 ≥ 1）。
        settings.worldLoadRadius =
            std::clamp(static_cast<int>(ReadFloat(world, "loadRadius", 3.0f)), 0, 16);
        settings.worldUnloadRadius =
            std::clamp(static_cast<int>(ReadFloat(world, "unloadRadius", 4.0f)), 0, 24);
        if (settings.worldUnloadRadius < settings.worldLoadRadius) {
            settings.worldUnloadRadius = settings.worldLoadRadius;
        }
        settings.worldUnloadDelaySec =
            std::clamp(ReadFloat(world, "unloadDelaySec", 1.5f), 0.0f, 10.0f);
        settings.worldEntitiesPerFrame =
            std::clamp(static_cast<int>(ReadFloat(world, "entitiesPerFrame", 256.0f)), 1, 4096);
        settings.worldGpuResourcesPerFrame = std::clamp(
            static_cast<int>(ReadFloat(world, "gpuResourcesPerFrame", 64.0f)), 1, 1024);
        settings.worldPackagesPerFrame =
            std::clamp(static_cast<int>(ReadFloat(world, "packagesPerFrame", 8.0f)), 1, 64);
    }

    if (const auto it = root.find("render"); it != root.end() && it->is_object()) {
        const nlohmann::json& render = *it;
        const int view = static_cast<int>(ReadFloat(render, "debugView", 0.0f));
        settings.renderDebugView = (view >= 0 && view < 6) ? view : 0;
    }

    if (const auto it = root.find("shadows"); it != root.end() && it->is_object()) {
        const nlohmann::json& shadows = *it;
        settings.shadowMaxDistance =
            std::clamp(ReadFloat(shadows, "maxDistance", 40.0f), 1.0f, 500.0f);
        settings.shadowSplitLambda =
            std::clamp(ReadFloat(shadows, "splitLambda", 0.75f), 0.0f, 1.0f);
        settings.shadowBlendFraction =
            std::clamp(ReadFloat(shadows, "blendFraction", 0.10f), 0.0f, 0.9f);
        settings.shadowDepthBias =
            std::clamp(ReadFloat(shadows, "depthBias", 0.0012f), 0.0f, 0.05f);
        settings.shadowSlopeBias =
            std::clamp(ReadFloat(shadows, "slopeBias", 0.0025f), 0.0f, 0.1f);
        settings.shadowNormalBias =
            std::clamp(ReadFloat(shadows, "normalBias", 0.02f), 0.0f, 1.0f);
        settings.shadowDebugView = ReadBool(shadows, "debugView", false);
        settings.shadowCascadeView = ReadBool(shadows, "cascadeView", false);
    }

    if (const auto it = root.find("post"); it != root.end() && it->is_object()) {
        const nlohmann::json& post = *it;
        settings.postEnabled = ReadBool(post, "enabled", false);
        const int samples = static_cast<int>(ReadFloat(post, "msaaSamples", 1.0f));
        settings.postMsaa = samples >= 4 ? 4 : (samples >= 2 ? 2 : 1);
        settings.postBloomEnabled = ReadBool(post, "bloomEnabled", true);
        settings.postBloomThreshold =
            std::clamp(ReadFloat(post, "bloomThreshold", 1.0f), 0.0f, 64.0f);
        settings.postBloomSoftKnee =
            std::clamp(ReadFloat(post, "bloomSoftKnee", 0.5f), 0.0f, 1.0f);
        settings.postBloomIntensity =
            std::clamp(ReadFloat(post, "bloomIntensity", 0.5f), 0.0f, 16.0f);
        settings.postTonemapEnabled = ReadBool(post, "tonemapEnabled", true);
        settings.postExposure = std::clamp(ReadFloat(post, "exposure", 1.0f), 0.01f, 16.0f);
        settings.postGradingEnabled = ReadBool(post, "gradingEnabled", true);
        const float defaults[3][3] = {{0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f}};
        float* targets[3] = {settings.postLift, settings.postGamma, settings.postGain};
        const float lo[3] = {-1.0f, 0.05f, 0.0f};
        const float hi[3] = {1.0f, 8.0f, 8.0f};
        const char* keys[3] = {"lift", "gamma", "gain"};
        for (int i = 0; i < 3; ++i) {
            if (const auto git = post.find(keys[i]); git != post.end() && git->is_array() &&
                                                      git->size() >= 3 &&
                                                      (*git)[0].is_number() &&
                                                      (*git)[1].is_number() &&
                                                      (*git)[2].is_number()) {
                for (int c = 0; c < 3; ++c) {
                    targets[i][c] = std::clamp((*git)[static_cast<std::size_t>(c)].get<float>(),
                                               lo[i], hi[i]);
                }
            } else {
                for (int c = 0; c < 3; ++c) {
                    targets[i][c] = defaults[i][c];
                }
            }
        }
        settings.postVignetteIntensity =
            std::clamp(ReadFloat(post, "vignetteIntensity", 0.0f), 0.0f, 1.0f);
        settings.postVignetteSoftness =
            std::clamp(ReadFloat(post, "vignetteSoftness", 0.5f), 0.0f, 1.0f);
        settings.postFxaaEnabled = ReadBool(post, "fxaaEnabled", true);
        settings.postFxaaEdgeThreshold =
            std::clamp(ReadFloat(post, "fxaaEdgeThreshold", 0.125f), 0.0f, 1.0f);
    }
    return settings;
}

gs::StreamConfig EditorSettings::ToStreamConfig() const {
    gs::StreamConfig config;
    config.loadRadius = worldLoadRadius;
    config.unloadRadius = worldUnloadRadius;
    config.unloadDelaySec = worldUnloadDelaySec;
    config.budget.entitiesPerFrame = worldEntitiesPerFrame;
    config.budget.gpuResourcesPerFrame = worldGpuResourcesPerFrame;
    config.budget.packagesPerFrame = worldPackagesPerFrame;
    return config;
}

void EditorSettings::SetStreamConfig(const gs::StreamConfig& config) {
    worldLoadRadius = config.loadRadius;
    worldUnloadRadius = config.unloadRadius;
    worldUnloadDelaySec = config.unloadDelaySec;
    worldEntitiesPerFrame = config.budget.entitiesPerFrame;
    worldGpuResourcesPerFrame = config.budget.gpuResourcesPerFrame;
    worldPackagesPerFrame = config.budget.packagesPerFrame;
}

bool EditorSettings::Save(const std::string& path) const {
    nlohmann::json root = nlohmann::json::object();
    root["lastScene"] = lastScene;

    nlohmann::json camera = nlohmann::json::object();
    camera["x"] = cameraX;
    camera["y"] = cameraY;
    camera["zoom"] = cameraZoom;
    root["camera"] = std::move(camera);

    nlohmann::json panels = nlohmann::json::object();
    panels["hierarchy"] = showHierarchy;
    panels["inspector"] = showInspector;
    panels["sceneView"] = showSceneView;
    panels["project"] = showProject;
    panels["console"] = showConsole;
    panels["renderSettings"] = showRenderSettings;
    panels["world"] = showWorld;
    panels["terrain"] = showTerrain;
    root["openPanels"] = std::move(panels);

    nlohmann::json render = nlohmann::json::object();
    render["debugView"] = renderDebugView;
    root["render"] = std::move(render);

    nlohmann::json sceneCamera = nlohmann::json::object();
    sceneCamera["fov"] = sceneCameraFov;
    sceneCamera["near"] = sceneCameraNear;
    sceneCamera["far"] = sceneCameraFar;
    sceneCamera["orbitMaxDistance"] = sceneCameraOrbitMaxDistance;
    root["sceneCamera"] = std::move(sceneCamera);

    nlohmann::json terrain = nlohmann::json::object();
    terrain["brush"] = terrainBrush;
    terrain["radius"] = terrainRadius;
    terrain["strength"] = terrainStrength;
    terrain["flattenHeight"] = terrainFlattenHeight;
    terrain["flattenUseSampledHeight"] = terrainFlattenUseSampledHeight;
    terrain["layerIndex"] = terrainLayerIndex;
    root["terrain"] = std::move(terrain);

    nlohmann::json world = nlohmann::json::object();
    world["loadRadius"] = worldLoadRadius;
    world["unloadRadius"] = worldUnloadRadius;
    world["unloadDelaySec"] = worldUnloadDelaySec;
    world["entitiesPerFrame"] = worldEntitiesPerFrame;
    world["gpuResourcesPerFrame"] = worldGpuResourcesPerFrame;
    world["packagesPerFrame"] = worldPackagesPerFrame;
    root["world"] = std::move(world);

    nlohmann::json shadows = nlohmann::json::object();
    shadows["maxDistance"] = shadowMaxDistance;
    shadows["splitLambda"] = shadowSplitLambda;
    shadows["blendFraction"] = shadowBlendFraction;
    shadows["depthBias"] = shadowDepthBias;
    shadows["slopeBias"] = shadowSlopeBias;
    shadows["normalBias"] = shadowNormalBias;
    shadows["debugView"] = shadowDebugView;
    shadows["cascadeView"] = shadowCascadeView;
    root["shadows"] = std::move(shadows);

    nlohmann::json post = nlohmann::json::object();
    post["enabled"] = postEnabled;
    post["msaaSamples"] = postMsaa;
    post["bloomEnabled"] = postBloomEnabled;
    post["bloomThreshold"] = postBloomThreshold;
    post["bloomSoftKnee"] = postBloomSoftKnee;
    post["bloomIntensity"] = postBloomIntensity;
    post["tonemapEnabled"] = postTonemapEnabled;
    post["exposure"] = postExposure;
    post["gradingEnabled"] = postGradingEnabled;
    post["lift"] = nlohmann::json::array({postLift[0], postLift[1], postLift[2]});
    post["gamma"] = nlohmann::json::array({postGamma[0], postGamma[1], postGamma[2]});
    post["gain"] = nlohmann::json::array({postGain[0], postGain[1], postGain[2]});
    post["vignetteIntensity"] = postVignetteIntensity;
    post["vignetteSoftness"] = postVignetteSoftness;
    post["fxaaEnabled"] = postFxaaEnabled;
    post["fxaaEdgeThreshold"] = postFxaaEdgeThreshold;
    root["post"] = std::move(post);

    const std::string text = root.dump(2);
    if (!gs::FileSystem::WriteText(path, text)) {
        GS_LOG_WARN("编辑器设置写入失败: {}", path);
        return false;
    }
    return true;
}

} // namespace gs::editor

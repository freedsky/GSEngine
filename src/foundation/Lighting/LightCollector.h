#pragma once

// 场景光照收集协议（M15.0；M15 收尾审查时从 framework/SceneLightVisitor.h 迁入 foundation）：
// Scene::CollectLights(LightCollector&) 的输出。
//
// 与 ISceneDrawVisitor 对称：Scene 只回答「场景里有哪些光源、世界位置/朝向是什么」，
// 选光、UBO 组装、阴影矩阵全部由 foundation/Lighting 与宿主完成。
// 本头文件只依赖 render 层纯数据类型（LightType / AmbientSky / FogSettings / LightData），
// 不出现 IRenderer3D 字样；放在 foundation 使依赖方向保持单向：
//   framework(Scene) → foundation(Lighting) → render(LightData)，
//   foundation 不再反向 include framework 目录。
// 宿主（编辑器 SceneViewPanel）消费 Scene::CollectLights 时同样直接 include 本头。

#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "render/LightData.h"

namespace gs {

// 一个 Light 组件在某帧的世界采样（非拥有纯数据）。
struct LightSample {
    LightType type = LightType::Point;
    glm::vec3 position{0.0f};
    glm::vec3 toLightDirection{0.0f, 0.0f, 1.0f}; // 指向光源的单位向量（sun/spot）
    glm::vec3 color{1.0f};
    float intensity = 1.0f;
    float range = 10.0f;
    float cosInner = 1.0f; // 聚光内锥半角的余弦
    float cosOuter = 1.0f; // 聚光外锥半角的余弦（<= cosInner）
    bool castShadow = false;
    int importantBias = 0;
    bool active = true;
    u32 order = 0; // 实体创建序（tie-break / 太阳选择）
};

// 全场景 AmbientLight 采样（取 active 且创建序最小的一个）。
struct AmbientSample {
    bool present = false;
    AmbientSky sky{};
    FogSettings fog{};
    float exposure = 1.0f;
};

struct LightCollector {
    std::vector<LightSample> lights;
    AmbientSample ambient;

    void Clear() {
        lights.clear();
        ambient = {};
    }
};

} // namespace gs

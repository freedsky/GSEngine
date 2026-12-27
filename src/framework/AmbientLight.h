#pragma once

#include <string_view>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "framework/Component.h"

namespace gs {

// ---- AmbientLight（M15.0）---------------------------------------------------
// 环境光组件：天穹三色梯度（天顶/地平线/地面）+ 强度 + 距离雾（无/线性/指数）+ 曝光。
// 全场景唯一：多个 AmbientLight 时取创建序靠前（Entity::order 最小）的一个，
// 多余的告警一次并忽略（与 Camera 的"取 priority 最大"不同，环境光是全局属性）。
class AmbientLight final : public Component {
public:
    enum class FogMode : u8 {
        None,
        Linear,
        Exponential,
    };

    [[nodiscard]] std::string_view TypeName() const noexcept override { return "AmbientLight"; }

    glm::vec3 skyZenith{0.32f, 0.42f, 0.62f};
    glm::vec3 skyEquator{0.38f, 0.42f, 0.50f};
    glm::vec3 skyGround{0.18f, 0.16f, 0.14f};
    float skyIntensity = 1.0f;

    FogMode fogMode = FogMode::None;
    glm::vec3 fogColor{0.50f, 0.54f, 0.62f};
    float fogStart = 10.0f;
    float fogEnd = 60.0f;
    float fogDensity = 0.02f;

    float exposure = 1.0f; // M15.5 HDR 后处理链读取（本期只序列化与展示）

    [[nodiscard]] static const char* FogModeName(FogMode mode) noexcept;
    [[nodiscard]] static FogMode ParseFogMode(std::string_view text) noexcept;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs

#pragma once

#include <string>
#include <string_view>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "framework/Component.h"

namespace gs {

// ---- Light（M15.0）----------------------------------------------------------
// 光源组件：方向光（Sun）/ 点光（Point）/ 聚光（Spot）。
//
// 朝向约定与 Camera 一致：光源沿实体本地 -Z 方向照射，指向光源的方向 = 世界矩阵 +Z 轴
// （归一化）。因此方向光的方向由 Transform 旋转决定，位置/缩放不影响光照。
// 场景中可有任意多个 Light，宿主经 Scene::CollectLights 收集后由 LightingAssembler
// 组装成 LightStack：太阳取首个启用的 Sun（无则兼容默认太阳），本地光按重要度选前 K 盏。
class Light final : public Component {
public:
    enum class Type : u8 {
        Sun,
        Point,
        Spot,
    };

    [[nodiscard]] std::string_view TypeName() const noexcept override { return "Light"; }

    Type type = Type::Point;
    glm::vec3 color{1.0f, 1.0f, 1.0f};
    float intensity = 1.0f;

    float range = 10.0f;                  // 点/聚光：最大影响距离
    float spotInner = 12.0f;              // 聚光内锥半角（度，0..89）
    float spotOuter = 20.0f;              // 聚光外锥半角（度，inner..89）
    bool castShadow = false;              // sun 独占级联；spot 后续抢图集；point 恒忽略
    int importantBias = 0;                // 选光重要度并列时的加性偏置

    // 枚举 ⇄ 序列化字符串（"sun" / "point" / "spot"）；未识别回落 Point。
    [[nodiscard]] static const char* TypeNameOf(Type value) noexcept;
    [[nodiscard]] static Type ParseType(std::string_view text) noexcept;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs

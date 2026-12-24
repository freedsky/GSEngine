#pragma once

#include <string>
#include <string_view>

#include <glm/glm.hpp>

#include "assets/AssetRef.h"
#include "core/Types.h"
#include "framework/Component.h"

namespace gs {

class ITexture;

// ---- 序列化辅助 -------------------------------------------------------------
// 手写类型检查而不是 json::value()：nlohmann 的 value() 在类型不符时**抛异常**，
// 而本工程禁用异常——读档遇到脏数据必须返回 false 而不是让进程中断。
// 缺字段一律"保留默认值"（文档 M4.6 规则），只有结构完全不可用才算失败。
namespace component_detail {

inline void WriteFloats(nlohmann::json& out, const char* key, const float* values,
                        std::size_t count) {
    out[key] = nlohmann::json::array();
    for (std::size_t i = 0; i < count; ++i) {
        out[key].push_back(values[i]);
    }
}

inline bool ReadFloats(const nlohmann::json& in, const char* key, float* dst, std::size_t count) {
    const auto it = in.find(key);
    if (it == in.end() || !it->is_array() || it->size() != count) {
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (!(*it)[i].is_number()) {
            return false;
        }
        dst[i] = (*it)[i].get<float>();
    }
    return true;
}

inline bool ReadFloat(const nlohmann::json& in, const char* key, float& dst) {
    const auto it = in.find(key);
    if (it == in.end() || !it->is_number()) {
        return false;
    }
    dst = it->get<float>();
    return true;
}

inline void WriteColor(nlohmann::json& out, const char* key, const glm::vec4& color) {
    const float values[4] = {color.r, color.g, color.b, color.a};
    WriteFloats(out, key, values, 4);
}

inline bool ReadColor(const nlohmann::json& in, const char* key, glm::vec4& color) {
    float values[4] = {color.r, color.g, color.b, color.a};
    if (!ReadFloats(in, key, values, 4)) {
        return false;
    }
    color = glm::vec4{values[0], values[1], values[2], values[3]};
    return true;
}

inline void ReadString(const nlohmann::json& in, const char* key, std::string& dst) {
    if (const auto it = in.find(key); it != in.end() && it->is_string()) {
        dst = it->get<std::string>();
    }
}

inline void ReadInt(const nlohmann::json& in, const char* key, int& dst) {
    if (const auto it = in.find(key); it != in.end() && it->is_number_integer()) {
        dst = it->get<int>();
    }
}

inline void ReadBool(const nlohmann::json& in, const char* key, bool& dst) {
    if (const auto it = in.find(key); it != in.end() && it->is_boolean()) {
        dst = it->get<bool>();
    }
}

} // namespace component_detail

// ---- SpriteRenderer ---------------------------------------------------------
// "把这个实体画成一个贴图矩形。" 位置来自 Transform，这里只管"长什么样"。
class SpriteRenderer final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "SpriteRenderer"; }

    // 纹理路径（序列化用）与运行时纹理指针。
    // 纹理**归 ResourceManager 所有**，场景不加载也不销毁它——所以这里
    // 只存非拥有指针；path 保留是为了让存档能复现，加载后由场景回填指针。
    std::string texturePath;
    const ITexture* texture = nullptr;
    AssetRef textureRef; // 稳定标识（id 可空；path 与 texturePath 语义一致）

    // 图集帧 UV（归一化 0..1）。Animator 逐帧改的就是这个值——
    // 换帧只动 UV 不动纹理，图集化的意义就在这里。
    Rect uv{0.0f, 0.0f, 1.0f, 1.0f};

    // 绘制尺寸（像素）。为 0 时用纹理原始尺寸。
    glm::vec2 size{0.0f, 0.0f};

    // 渲染排序层：数值大的后画（压在上面）。Pong 的场地=0、比分=1 就是这个。
    int layer = 0;

    glm::vec4 color{1.0f, 1.0f, 1.0f, 1.0f};

    // 基准尺寸解析（渲染与拾取共用，避免两处各写一份规则）：
    // 显式 size（两轴都 > 0）优先 → 纹理原始尺寸 → 1×1（无纹理纯色块给个可见默认尺寸）。
    // 世界缩放由调用方乘 WorldScale()。
    [[nodiscard]] glm::vec2 BaseSize() const noexcept;

    void ToJson(nlohmann::json& out) const override {
        out["texture"] = texturePath;
        if (!textureRef.id.empty()) {
            out["asset"] = textureRef.id;
        }
        const float uvValues[4] = {uv.x, uv.y, uv.width, uv.height};
        component_detail::WriteFloats(out, "uv", uvValues, 4);
        const float sizeValues[2] = {size.x, size.y};
        component_detail::WriteFloats(out, "size", sizeValues, 2);
        out["layer"] = layer;
        const float colorValues[4] = {color.r, color.g, color.b, color.a};
        component_detail::WriteFloats(out, "color", colorValues, 4);
    }

    bool FromJson(const nlohmann::json& in) override {
        if (!in.is_object()) {
            return false;
        }
        component_detail::ReadString(in, "texture", texturePath);
        component_detail::ReadString(in, "asset", textureRef.id);
        float uvValues[4] = {uv.x, uv.y, uv.width, uv.height};
        if (component_detail::ReadFloats(in, "uv", uvValues, 4)) {
            uv = Rect{uvValues[0], uvValues[1], uvValues[2], uvValues[3]};
        }
        float sizeValues[2] = {size.x, size.y};
        if (component_detail::ReadFloats(in, "size", sizeValues, 2)) {
            size = glm::vec2{sizeValues[0], sizeValues[1]};
        }
        component_detail::ReadInt(in, "layer", layer);
        float colorValues[4] = {color.r, color.g, color.b, color.a};
        if (component_detail::ReadFloats(in, "color", colorValues, 4)) {
            color = glm::vec4{colorValues[0], colorValues[1], colorValues[2], colorValues[3]};
        }
        return true;
    }
};

// ---- BoxCollider ------------------------------------------------------------
// 轴对齐碰撞盒数据。M4 只负责"存得住、改得动"，
// 检测与推挤留给需要它的里程碑（M6 战斗/移动）。
class BoxCollider final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "BoxCollider"; }

    glm::vec2 size{32.0f, 32.0f};
    glm::vec2 offset{0.0f, 0.0f}; // 相对 Transform 原点的偏移（脚下碰撞盒常用）
    bool isTrigger = false;       // true = 只报告重叠，不阻挡

    void ToJson(nlohmann::json& out) const override {
        const float sizeValues[2] = {size.x, size.y};
        component_detail::WriteFloats(out, "size", sizeValues, 2);
        const float offsetValues[2] = {offset.x, offset.y};
        component_detail::WriteFloats(out, "offset", offsetValues, 2);
        out["trigger"] = isTrigger;
    }

    bool FromJson(const nlohmann::json& in) override {
        if (!in.is_object()) {
            return false;
        }
        float sizeValues[2] = {size.x, size.y};
        if (component_detail::ReadFloats(in, "size", sizeValues, 2)) {
            size = glm::vec2{sizeValues[0], sizeValues[1]};
        }
        float offsetValues[2] = {offset.x, offset.y};
        if (component_detail::ReadFloats(in, "offset", offsetValues, 2)) {
            offset = glm::vec2{offsetValues[0], offsetValues[1]};
        }
        component_detail::ReadBool(in, "trigger", isTrigger);
        return true;
    }
};

// ---- CameraTarget -----------------------------------------------------------
// 标记组件：相机跟随这个实体。存在与否即"是否跟随"——
// 不做 bool enabled：实体上挂着这个组件就是要被跟随，去掉组件就是取消，
// 一个状态两种表达方式是 bug 的温床。
class CameraTarget final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "CameraTarget"; }

    glm::vec2 offset{0.0f, 0.0f}; // 相机相对实体的偏移（例如抬头看向前方）

    void ToJson(nlohmann::json& out) const override {
        const float offsetValues[2] = {offset.x, offset.y};
        component_detail::WriteFloats(out, "offset", offsetValues, 2);
    }

    bool FromJson(const nlohmann::json& in) override {
        if (!in.is_object()) {
            return false;
        }
        float offsetValues[2] = {offset.x, offset.y};
        if (component_detail::ReadFloats(in, "offset", offsetValues, 2)) {
            offset = glm::vec2{offsetValues[0], offsetValues[1]};
        }
        return true;
    }
};

} // namespace gs

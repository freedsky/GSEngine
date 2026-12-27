#include "framework/MeshRenderer.h"

#include <string>

#include <glm/gtc/matrix_transform.hpp>

#include "core/Log.h"
#include "framework/Components.h" // component_detail 读写辅助

namespace gs {
namespace {

// 未识别的 primitive 值只告警一次：撤销/重做或反复加载同一份脏存档时不刷屏。
bool g_LoggedUnknownPrimitive = false;

} // namespace

const char* MeshRenderer::PrimitiveName(Primitive primitive) noexcept {
    switch (primitive) {
        case Primitive::Plane:
            return "plane";
        case Primitive::Terrain:
            return "terrain";
        case Primitive::Box:
        default:
            return "box";
    }
}

glm::mat4 MeshRenderer::ModelMatrix(const glm::mat4& worldMatrix) const {
    // 单位图元 Mesh 全局只有一份，实体尺寸不进缓存 key，统一经模型矩阵缩放。
    return worldMatrix * glm::scale(glm::mat4(1.0f), size);
}

void MeshRenderer::ToJson(nlohmann::json& out) const {
    out["primitive"] = PrimitiveName(primitive);
    const float sizeValues[3] = {size.x, size.y, size.z};
    component_detail::WriteFloats(out, "size", sizeValues, 3);
    if (!modelPath.empty()) {
        // 只在非空时写入：纯图元实体的存档与 M8 完全一致（缺字段读取即空串）。
        out["model"] = modelPath;
    }
    out["texture"] = texturePath;
    if (!textureRef.id.empty()) {
        out["asset"] = textureRef.id;
    }
    if (!modelRef.id.empty()) {
        out["asset_model"] = modelRef.id;
    }
    const float colorValues[4] = {color.r, color.g, color.b, color.a};
    component_detail::WriteFloats(out, "color", colorValues, 4);
    if (!receiveLight) {
        out["receiveLight"] = false;
    }
    if (alphaTest) {
        out["alphaTest"] = true;
        if (alphaCutoff != 0.5f) {
            out["alphaCutoff"] = alphaCutoff;
        }
    }
    if (translucent) {
        out["translucent"] = true;
    }
}

bool MeshRenderer::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }

    // primitive：缺字段保留默认（Box）；存在但无法识别 → 回落 Box + 告警一次（与 v1 容错风格一致）。
    const auto primitiveIt = in.find("primitive");
    if (primitiveIt != in.end()) {
        if (primitiveIt->is_string()) {
            const std::string value = primitiveIt->get<std::string>();
            if (value == "box") {
                primitive = Primitive::Box;
            } else if (value == "plane") {
                primitive = Primitive::Plane;
            } else if (value == "terrain") {
                primitive = Primitive::Terrain;
            } else {
                if (!g_LoggedUnknownPrimitive) {
                    g_LoggedUnknownPrimitive = true;
                    GS_LOG_WARN("MeshRenderer: 未识别的 primitive '{}'，已回落为 box", value);
                }
                primitive = Primitive::Box;
            }
        } else {
            if (!g_LoggedUnknownPrimitive) {
                g_LoggedUnknownPrimitive = true;
                GS_LOG_WARN("MeshRenderer: primitive 字段不是字符串，已回落为 box");
            }
            primitive = Primitive::Box;
        }
    }

    float sizeValues[3] = {size.x, size.y, size.z};
    if (component_detail::ReadFloats(in, "size", sizeValues, 3)) {
        size = glm::vec3{sizeValues[0], sizeValues[1], sizeValues[2]};
    }
    component_detail::ReadString(in, "model", modelPath);
    component_detail::ReadString(in, "texture", texturePath);
    component_detail::ReadString(in, "asset", textureRef.id);
    component_detail::ReadString(in, "asset_model", modelRef.id);
    float colorValues[4] = {color.r, color.g, color.b, color.a};
    if (component_detail::ReadFloats(in, "color", colorValues, 4)) {
        color = glm::vec4{colorValues[0], colorValues[1], colorValues[2], colorValues[3]};
    }
    receiveLight = true;
    component_detail::ReadBool(in, "receiveLight", receiveLight);
    alphaTest = false;
    component_detail::ReadBool(in, "alphaTest", alphaTest);
    alphaCutoff = 0.5f;
    if (alphaTest) {
        component_detail::ReadFloat(in, "alphaCutoff", alphaCutoff);
    }
    if (alphaCutoff < 0.0f) {
        alphaCutoff = 0.0f;
    } else if (alphaCutoff > 1.0f) {
        alphaCutoff = 1.0f;
    }
    translucent = false;
    component_detail::ReadBool(in, "translucent", translucent);
    return true;
}

} // namespace gs

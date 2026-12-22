#pragma once

// ---- 物理组件 JSON 容错读取辅助（M9.7）--------------------------------------
// 8 个物理组件（Rigidbody/Collider/CharacterController/PlatformMover 2D/3D）的
// FromJson 统一使用：逐字段容错，脏字段（类型错/非有限/越界）记 WARN 并保留组件
// 默认值，只有顶层不是 object 才返回 false（整组件跳过）。严禁抛出异常。

#include <cmath>
#include <cstddef>
#include <cstdint>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include "core/Log.h"
#include "core/Types.h"

namespace gs::physics_json {

enum class Status {
    Missing,
    Ok,
    Invalid,
};

inline void WarnInvalidField(const char* component, const char* key) {
    GS_LOG_WARN("{}: 字段 '{}' 类型非法或非有限值，保留默认值", component, key);
}

inline void WarnRangeField(const char* component, const char* key, const char* rangeDesc) {
    GS_LOG_WARN("{}: 字段 '{}' 超出合法范围（{}），保留默认值", component, key, rangeDesc);
}

inline Status ReadNumber(const nlohmann::json& in, const char* key, double& out) {
    const auto it = in.find(key);
    if (it == in.end()) {
        return Status::Missing;
    }
    if (!it->is_number()) {
        return Status::Invalid;
    }
    const double value = it->get<double>();
    if (!std::isfinite(value)) {
        return Status::Invalid;
    }
    out = value;
    return Status::Ok;
}

inline Status ReadFloat(const nlohmann::json& in, const char* key, float& out) {
    double value = 0.0;
    const Status status = ReadNumber(in, key, value);
    if (status != Status::Ok) {
        return status;
    }
    const float converted = static_cast<float>(value);
    if (!std::isfinite(converted)) {
        return Status::Invalid;
    }
    out = converted;
    return Status::Ok;
}

inline Status ReadBool(const nlohmann::json& in, const char* key, bool& out) {
    const auto it = in.find(key);
    if (it == in.end()) {
        return Status::Missing;
    }
    if (!it->is_boolean()) {
        return Status::Invalid;
    }
    out = it->get<bool>();
    return Status::Ok;
}

inline Status ReadU32(const nlohmann::json& in, const char* key, u32& out) {
    const auto it = in.find(key);
    if (it == in.end()) {
        return Status::Missing;
    }
    if (it->is_number_unsigned()) {
        const u64 value = it->get<u64>();
        if (value > 0xFFFFFFFFull) {
            return Status::Invalid;
        }
        out = static_cast<u32>(value);
        return Status::Ok;
    }
    if (it->is_number_integer()) {
        const i64 value = it->get<i64>();
        if (value < 0 || value > static_cast<i64>(0xFFFFFFFFu)) {
            return Status::Invalid;
        }
        out = static_cast<u32>(value);
        return Status::Ok;
    }
    return Status::Invalid;
}

inline Status ReadVec2(const nlohmann::json& in, const char* key, glm::vec2& out) {
    const auto it = in.find(key);
    if (it == in.end()) {
        return Status::Missing;
    }
    if (!it->is_array() || it->size() != 2) {
        return Status::Invalid;
    }
    float values[2]{};
    for (size_t i = 0; i < 2; ++i) {
        const auto& item = (*it)[i];
        if (!item.is_number()) {
            return Status::Invalid;
        }
        const double value = item.get<double>();
        if (!std::isfinite(value)) {
            return Status::Invalid;
        }
        values[i] = static_cast<float>(value);
        if (!std::isfinite(values[i])) {
            return Status::Invalid;
        }
    }
    out = glm::vec2{values[0], values[1]};
    return Status::Ok;
}

inline Status ReadVec3(const nlohmann::json& in, const char* key, glm::vec3& out) {
    const auto it = in.find(key);
    if (it == in.end()) {
        return Status::Missing;
    }
    if (!it->is_array() || it->size() != 3) {
        return Status::Invalid;
    }
    float values[3]{};
    for (size_t i = 0; i < 3; ++i) {
        const auto& item = (*it)[i];
        if (!item.is_number()) {
            return Status::Invalid;
        }
        const double value = item.get<double>();
        if (!std::isfinite(value)) {
            return Status::Invalid;
        }
        values[i] = static_cast<float>(value);
        if (!std::isfinite(values[i])) {
            return Status::Invalid;
        }
    }
    out = glm::vec3{values[0], values[1], values[2]};
    return Status::Ok;
}

// 四元数写入顺序 x,y,z,w（与组件 ToJson 一致）；长度平方须 > 1e-6，成功后归一化。
inline Status ReadQuat(const nlohmann::json& in, const char* key, glm::quat& out) {
    const auto it = in.find(key);
    if (it == in.end()) {
        return Status::Missing;
    }
    if (!it->is_array() || it->size() != 4) {
        return Status::Invalid;
    }
    float values[4]{};
    for (size_t i = 0; i < 4; ++i) {
        const auto& item = (*it)[i];
        if (!item.is_number()) {
            return Status::Invalid;
        }
        const double value = item.get<double>();
        if (!std::isfinite(value)) {
            return Status::Invalid;
        }
        values[i] = static_cast<float>(value);
        if (!std::isfinite(values[i])) {
            return Status::Invalid;
        }
    }
    const glm::quat raw{values[3], values[0], values[1], values[2]};
    const float lengthSquared = glm::dot(raw, raw);
    if (!(lengthSquared > 1.0e-6f)) {
        return Status::Invalid;
    }
    out = glm::normalize(raw);
    return Status::Ok;
}

template <typename Predicate>
inline bool ReadFloatChecked(const nlohmann::json& in, const char* component, const char* key,
                             float& out, Predicate&& predicate, const char* rangeDesc) {
    float value = 0.0f;
    const Status status = ReadFloat(in, key, value);
    if (status == Status::Missing) {
        return false;
    }
    if (status == Status::Invalid) {
        WarnInvalidField(component, key);
        return false;
    }
    if (!predicate(value)) {
        WarnRangeField(component, key, rangeDesc);
        return false;
    }
    out = value;
    return true;
}

inline bool ReadFloatField(const nlohmann::json& in, const char* component, const char* key,
                           float& out) {
    float value = 0.0f;
    const Status status = ReadFloat(in, key, value);
    if (status == Status::Missing) {
        return false;
    }
    if (status == Status::Invalid) {
        WarnInvalidField(component, key);
        return false;
    }
    out = value;
    return true;
}

inline bool ReadBoolField(const nlohmann::json& in, const char* component, const char* key,
                          bool& out) {
    bool value = false;
    const Status status = ReadBool(in, key, value);
    if (status == Status::Missing) {
        return false;
    }
    if (status == Status::Invalid) {
        WarnInvalidField(component, key);
        return false;
    }
    out = value;
    return true;
}

inline bool ReadU32Field(const nlohmann::json& in, const char* component, const char* key,
                         u32& out) {
    u32 value = 0;
    const Status status = ReadU32(in, key, value);
    if (status == Status::Missing) {
        return false;
    }
    if (status == Status::Invalid) {
        WarnInvalidField(component, key);
        return false;
    }
    out = value;
    return true;
}

template <typename Predicate>
inline bool ReadVec2Checked(const nlohmann::json& in, const char* component, const char* key,
                            glm::vec2& out, Predicate&& predicate, const char* rangeDesc) {
    glm::vec2 value{0.0f, 0.0f};
    const Status status = ReadVec2(in, key, value);
    if (status == Status::Missing) {
        return false;
    }
    if (status == Status::Invalid) {
        WarnInvalidField(component, key);
        return false;
    }
    if (!predicate(value)) {
        WarnRangeField(component, key, rangeDesc);
        return false;
    }
    out = value;
    return true;
}

inline bool ReadVec2Field(const nlohmann::json& in, const char* component, const char* key,
                          glm::vec2& out) {
    glm::vec2 value{0.0f, 0.0f};
    const Status status = ReadVec2(in, key, value);
    if (status == Status::Missing) {
        return false;
    }
    if (status == Status::Invalid) {
        WarnInvalidField(component, key);
        return false;
    }
    out = value;
    return true;
}

template <typename Predicate>
inline bool ReadVec3Checked(const nlohmann::json& in, const char* component, const char* key,
                            glm::vec3& out, Predicate&& predicate, const char* rangeDesc) {
    glm::vec3 value{0.0f, 0.0f, 0.0f};
    const Status status = ReadVec3(in, key, value);
    if (status == Status::Missing) {
        return false;
    }
    if (status == Status::Invalid) {
        WarnInvalidField(component, key);
        return false;
    }
    if (!predicate(value)) {
        WarnRangeField(component, key, rangeDesc);
        return false;
    }
    out = value;
    return true;
}

inline bool ReadVec3Field(const nlohmann::json& in, const char* component, const char* key,
                          glm::vec3& out) {
    glm::vec3 value{0.0f, 0.0f, 0.0f};
    const Status status = ReadVec3(in, key, value);
    if (status == Status::Missing) {
        return false;
    }
    if (status == Status::Invalid) {
        WarnInvalidField(component, key);
        return false;
    }
    out = value;
    return true;
}

inline bool ReadQuatField(const nlohmann::json& in, const char* component, const char* key,
                          glm::quat& out) {
    glm::quat value{1.0f, 0.0f, 0.0f, 0.0f};
    const Status status = ReadQuat(in, key, value);
    if (status == Status::Missing) {
        return false;
    }
    if (status == Status::Invalid) {
        WarnInvalidField(component, key);
        return false;
    }
    out = value;
    return true;
}

} // namespace gs::physics_json

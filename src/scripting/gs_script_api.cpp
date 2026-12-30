#include "scripting/gs_script_api.h"

#include <cmath>
#include <string_view>
#include <type_traits>

#include <glm/glm.hpp>

#include "core/Event.h"
#include "core/Log.h"
#include "framework/Entity.h"
#include "framework/Scene.h"
#include "framework/Transform.h"
#include "platform/Input.h"
#include "scripting/ComponentAccess.h"
#include "scripting/ScriptSystem.h"

static_assert(std::is_trivially_copyable_v<GsScriptApi>,
              "GsScriptApi 必须可平凡拷贝（跨 DLL 交接的 POD 表）");
// 2 个 u32 头 + 32 个函数指针（log3 / entity7 / transform10 / time2 / input4 / component6）。
static_assert(sizeof(GsScriptApi) == 2 * sizeof(uint32_t) + 32 * sizeof(void*),
              "GsScriptApi 字段布局与台账不符");

namespace {

constexpr int kMaxKeyCode = static_cast<int>(gs::Key::RightAlt);
constexpr int kMouseButtonCount = gs::kMouseButtonCount;

GsEntityId PackEntityId(gs::EntityId id) {
    return (static_cast<GsEntityId>(id.index) << 32) | static_cast<GsEntityId>(id.generation);
}

gs::EntityId UnpackEntityId(GsEntityId raw) {
    gs::EntityId id;
    id.index = static_cast<decltype(id.index)>(raw >> 32);
    id.generation = static_cast<decltype(id.generation)>(raw & 0xFFFFFFFFu);
    return id;
}

gs::Scene* CurrentScene() {
    return gs::ScriptSystem::Instance().CurrentScene();
}

gs::Entity* FindEntity(GsEntityId raw) {
    gs::Scene* scene = CurrentScene();
    if (scene == nullptr || raw == 0) {
        return nullptr;
    }
    return scene->Find(UnpackEntityId(raw));
}

gs::Transform* FindTransform(GsEntityId raw) {
    gs::Entity* entity = FindEntity(raw);
    return entity != nullptr ? &entity->transform : nullptr;
}

void GsLogInfo(const char* msg) {
    GS_LOG_INFO("{}", std::string_view{msg != nullptr ? msg : ""});
}

void GsLogWarn(const char* msg) {
    GS_LOG_WARN("{}", std::string_view{msg != nullptr ? msg : ""});
}

void GsLogError(const char* msg) {
    GS_LOG_ERROR("{}", std::string_view{msg != nullptr ? msg : ""});
}

// ---- entity（7）----

bool GsEntityIsValid(GsEntityId id) {
    return FindEntity(id) != nullptr;
}

const char* GsEntityGetName(GsEntityId id) {
    gs::Entity* entity = FindEntity(id);
    return entity != nullptr ? entity->name.c_str() : nullptr;
}

void GsEntitySetName(GsEntityId id, const char* name) {
    gs::Entity* entity = FindEntity(id);
    if (entity != nullptr && name != nullptr) {
        entity->name = name;
    }
}

bool GsEntityIsActive(GsEntityId id) {
    gs::Entity* entity = FindEntity(id);
    return entity != nullptr && entity->active;
}

void GsEntitySetActive(GsEntityId id, bool active) {
    if (FindEntity(id) != nullptr) {
        gs::ScriptSystem::Instance().RequestSetActive(UnpackEntityId(id), active);
    }
}

bool GsEntityFindByName(const char* name, GsEntityId* out) {
    gs::Scene* scene = CurrentScene();
    if (scene == nullptr || name == nullptr) {
        return false;
    }
    gs::Entity* entity = scene->FindByName(name);
    if (entity == nullptr) {
        return false;
    }
    if (out != nullptr) {
        *out = PackEntityId(entity->id);
    }
    return true;
}

void GsEntityDestroy(GsEntityId id) {
    if (FindEntity(id) != nullptr) {
        gs::ScriptSystem::Instance().RequestDestroy(UnpackEntityId(id));
    }
}

// ---- transform（10）----

void GsTransformGetLocalPos(GsEntityId id, float out[3]) {
    if (out == nullptr) {
        return;
    }
    gs::Transform* transform = FindTransform(id);
    const glm::vec3 value = transform != nullptr ? transform->GetLocalPosition() : glm::vec3{0.0f};
    out[0] = value.x;
    out[1] = value.y;
    out[2] = value.z;
}

void GsTransformSetLocalPos(GsEntityId id, const float in[3]) {
    gs::Transform* transform = FindTransform(id);
    if (transform != nullptr && in != nullptr) {
        transform->SetLocalPosition(glm::vec3{in[0], in[1], in[2]});
    }
}

void GsTransformGetLocalRot(GsEntityId id, float out[4]) {
    if (out == nullptr) {
        return;
    }
    gs::Transform* transform = FindTransform(id);
    const glm::quat value =
        transform != nullptr ? transform->GetLocalQuat() : glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
    out[0] = value.x;
    out[1] = value.y;
    out[2] = value.z;
    out[3] = value.w;
}

void GsTransformSetLocalRot(GsEntityId id, const float in[4]) {
    gs::Transform* transform = FindTransform(id);
    if (transform == nullptr || in == nullptr) {
        return;
    }
    glm::quat rotation{in[3], in[0], in[1], in[2]}; // glm 构造顺序 (w, x, y, z)
    const float length = std::sqrt(in[0] * in[0] + in[1] * in[1] + in[2] * in[2] + in[3] * in[3]);
    if (length < 1e-6f) {
        rotation = glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    transform->SetLocalRotation(rotation);
}

void GsTransformGetLocalScale(GsEntityId id, float out[3]) {
    if (out == nullptr) {
        return;
    }
    gs::Transform* transform = FindTransform(id);
    const glm::vec3 value = transform != nullptr ? transform->GetLocalScale() : glm::vec3{1.0f};
    out[0] = value.x;
    out[1] = value.y;
    out[2] = value.z;
}

void GsTransformSetLocalScale(GsEntityId id, const float in[3]) {
    gs::Transform* transform = FindTransform(id);
    if (transform != nullptr && in != nullptr) {
        transform->SetLocalScale(glm::vec3{in[0], in[1], in[2]});
    }
}

void GsTransformGetWorldPos(GsEntityId id, float out[3]) {
    if (out == nullptr) {
        return;
    }
    gs::Transform* transform = FindTransform(id);
    const glm::vec3 value =
        transform != nullptr ? transform->WorldPosition3D() : glm::vec3{0.0f};
    out[0] = value.x;
    out[1] = value.y;
    out[2] = value.z;
}

void GsTransformSetWorldPos(GsEntityId id, const float in[3]) {
    gs::Transform* transform = FindTransform(id);
    if (transform == nullptr || in == nullptr) {
        return;
    }
    const glm::vec3 world{in[0], in[1], in[2]};
    gs::Transform* parent = transform->GetParent();
    if (parent == nullptr) {
        transform->SetLocalPosition(world);
        return;
    }
    const glm::mat4 inverseParent = glm::inverse(parent->WorldMatrix());
    const glm::vec3 local = glm::vec3{inverseParent * glm::vec4{world, 1.0f}};
    transform->SetLocalPosition(local);
}

bool GsTransformGetParent(GsEntityId id, GsEntityId* out) {
    gs::Transform* transform = FindTransform(id);
    gs::Scene* scene = CurrentScene();
    if (transform == nullptr || scene == nullptr) {
        return false;
    }
    gs::Transform* parent = transform->GetParent();
    if (parent == nullptr) {
        return false;
    }
    bool found = false;
    scene->ForEachEntity([&](gs::Entity& entity) {
        if (!found && &entity.transform == parent) {
            if (out != nullptr) {
                *out = PackEntityId(entity.id);
            }
            found = true;
        }
    });
    return found;
}

void GsTransformSetParent(GsEntityId id, GsEntityId newParent) {
    gs::Transform* transform = FindTransform(id);
    if (transform == nullptr) {
        return;
    }
    gs::Transform* parentTransform = newParent != 0 ? FindTransform(newParent) : nullptr;
    transform->SetParent(parentTransform);
}

// ---- time（2）----

float GsTimeDelta() {
    return gs::ScriptSystem::Instance().LastDeltaSeconds();
}

double GsTimeSinceStart() {
    return gs::ScriptSystem::Instance().ElapsedSeconds();
}

// ---- input（4）----

bool GsInputKeyDown(int32_t key) {
    const gs::IInput* input = gs::ScriptSystem::Instance().Input();
    if (input == nullptr || key < 0 || key > kMaxKeyCode) {
        return false;
    }
    return input->IsKeyDown(static_cast<gs::Key>(key));
}

bool GsInputKeyPressed(int32_t key) {
    const gs::IInput* input = gs::ScriptSystem::Instance().Input();
    if (input == nullptr || key < 0 || key > kMaxKeyCode) {
        return false;
    }
    return input->WasKeyPressed(static_cast<gs::Key>(key));
}

bool GsInputKeyReleased(int32_t key) {
    const gs::IInput* input = gs::ScriptSystem::Instance().Input();
    if (input == nullptr || key < 0 || key > kMaxKeyCode) {
        return false;
    }
    return input->WasKeyReleased(static_cast<gs::Key>(key));
}

bool GsInputMouseButtonPressed(int32_t button) {
    const gs::IInput* input = gs::ScriptSystem::Instance().Input();
    if (input == nullptr || button < 0 || button >= kMouseButtonCount) {
        return false;
    }
    return input->WasMouseButtonPressed(static_cast<gs::MouseButton>(button));
}

// ---- component（6，S5）----

bool GsComponentGet(GsEntityId entityRaw, const char* typeName, GsComponentId* out) {
    gs::Scene* scene = CurrentScene();
    gs::Entity* entity = FindEntity(entityRaw);
    if (scene == nullptr || entity == nullptr || typeName == nullptr || out == nullptr ||
        typeName[0] == '\0') {
        return false;
    }
    const GsComponentId handle =
        gs::ComponentAccess::Instance().Acquire(*scene, entity->id, typeName);
    if (handle == 0) {
        return false;
    }
    *out = handle;
    return true;
}

bool GsComponentIsValid(GsComponentId id) {
    return gs::ComponentAccess::Instance().IsValid(id, CurrentScene());
}

const char* GsComponentGetType(GsComponentId id) {
    return gs::ComponentAccess::Instance().GetTypeNameCStr(id, CurrentScene());
}

GsEntityId GsComponentGetEntity(GsComponentId id) {
    return gs::ComponentAccess::Instance().GetEntityRaw(id, CurrentScene());
}

const char* GsComponentGetField(GsComponentId id, const char* fieldName) {
    return gs::ComponentAccess::Instance().GetFieldCStr(id, CurrentScene(), fieldName);
}

bool GsComponentSetField(GsComponentId id, const char* fieldName, const char* jsonValue) {
    return gs::ComponentAccess::Instance().SetField(id, CurrentScene(), fieldName, jsonValue);
}

GsScriptApi MakeScriptApiTable() {
    GsScriptApi api{};
    api.apiVersion = GS_SCRIPT_API_VERSION;
    api.structSize = static_cast<uint32_t>(sizeof(GsScriptApi));

    api.log_info = &GsLogInfo;
    api.log_warn = &GsLogWarn;
    api.log_error = &GsLogError;

    api.entity_is_valid = &GsEntityIsValid;
    api.entity_get_name = &GsEntityGetName;
    api.entity_set_name = &GsEntitySetName;
    api.entity_is_active = &GsEntityIsActive;
    api.entity_set_active = &GsEntitySetActive;
    api.entity_find_by_name = &GsEntityFindByName;
    api.entity_destroy = &GsEntityDestroy;

    api.transform_get_local_pos = &GsTransformGetLocalPos;
    api.transform_set_local_pos = &GsTransformSetLocalPos;
    api.transform_get_local_rot = &GsTransformGetLocalRot;
    api.transform_set_local_rot = &GsTransformSetLocalRot;
    api.transform_get_local_scale = &GsTransformGetLocalScale;
    api.transform_set_local_scale = &GsTransformSetLocalScale;
    api.transform_get_world_pos = &GsTransformGetWorldPos;
    api.transform_set_world_pos = &GsTransformSetWorldPos;
    api.transform_get_parent = &GsTransformGetParent;
    api.transform_set_parent = &GsTransformSetParent;

    api.time_delta = &GsTimeDelta;
    api.time_since_start = &GsTimeSinceStart;

    api.input_key_down = &GsInputKeyDown;
    api.input_key_pressed = &GsInputKeyPressed;
    api.input_key_released = &GsInputKeyReleased;
    api.input_mouse_button_pressed = &GsInputMouseButtonPressed;

    api.component_get = &GsComponentGet;
    api.component_is_valid = &GsComponentIsValid;
    api.component_get_type = &GsComponentGetType;
    api.component_get_entity = &GsComponentGetEntity;
    api.component_get_field = &GsComponentGetField;
    api.component_set_field = &GsComponentSetField;
    return api;
}

} // namespace

extern "C" GS_SCRIPT_API_EXPORT const GsScriptApi* GsScriptApiGetTable(void) {
    static const GsScriptApi s_Table = MakeScriptApiTable();
    return &s_Table;
}

#include "scripting/ComponentAccess.h"

#include <utility>

#include <nlohmann/json.hpp>

#include "framework/Component.h"
#include "framework/Entity.h"
#include "framework/Scene.h"

namespace gs {
namespace {

GsEntityId PackEntityId(EntityId id) {
    return (static_cast<GsEntityId>(id.index) << 32) | static_cast<GsEntityId>(id.generation);
}

} // namespace

ComponentAccess& ComponentAccess::Instance() {
    static ComponentAccess s_Instance;
    return s_Instance;
}

void ComponentAccess::Clear() {
    m_Entries.clear();
    m_Lookup.clear();
    m_LastString.clear();
}

std::string ComponentAccess::MakeKey(EntityId entity, std::string_view typeName) {
    return std::to_string(entity.index) + ":" + std::to_string(entity.generation) + "|" +
           std::string{typeName};
}

GsComponentId ComponentAccess::Acquire(Scene& scene, EntityId entity, std::string_view typeName) {
    if (typeName.empty()) {
        return 0;
    }
    Entity* target = scene.Find(entity);
    if (target == nullptr) {
        return 0;
    }
    Component* found = nullptr;
    for (const auto& component : target->Components()) {
        if (component != nullptr && component->TypeName() == typeName) {
            found = component.get();
            break;
        }
    }
    if (found == nullptr) {
        return 0;
    }
    const std::string key = MakeKey(entity, typeName);
    const auto existing = m_Lookup.find(key);
    if (existing != m_Lookup.end()) {
        // 已有句柄仍可解析（类型/实体一致）则复用；否则重新分配。
        Component* resolved = Resolve(existing->second, &scene);
        if (resolved != nullptr) {
            return existing->second;
        }
    }
    const GsComponentId handle = m_NextHandle++;
    Entry entry;
    entry.entity = entity;
    entry.typeName = std::string{typeName};
    m_Entries[handle] = std::move(entry);
    m_Lookup[key] = handle;
    return handle;
}

Component* ComponentAccess::Resolve(GsComponentId handle, Scene* scene, Entry** outEntry) {
    if (scene == nullptr || handle == 0) {
        return nullptr;
    }
    const auto it = m_Entries.find(handle);
    if (it == m_Entries.end()) {
        return nullptr;
    }
    Entity* entity = scene->Find(it->second.entity);
    if (entity == nullptr) {
        return nullptr;
    }
    for (const auto& component : entity->Components()) {
        if (component != nullptr && component->TypeName() == it->second.typeName) {
            if (outEntry != nullptr) {
                *outEntry = &it->second;
            }
            return component.get();
        }
    }
    return nullptr;
}

bool ComponentAccess::IsValid(GsComponentId handle, Scene* scene) const {
    return const_cast<ComponentAccess*>(this)->Resolve(handle, scene) != nullptr;
}

const char* ComponentAccess::GetTypeNameCStr(GsComponentId handle, Scene* scene) {
    Component* component = Resolve(handle, scene);
    if (component == nullptr) {
        return nullptr;
    }
    m_LastString = std::string{component->TypeName()};
    return m_LastString.c_str();
}

GsEntityId ComponentAccess::GetEntityRaw(GsComponentId handle, Scene* scene) const {
    Entry* entry = nullptr;
    ComponentAccess* self = const_cast<ComponentAccess*>(this);
    if (self->Resolve(handle, scene, &entry) == nullptr || entry == nullptr) {
        return 0;
    }
    return PackEntityId(entry->entity);
}

const char* ComponentAccess::GetFieldCStr(GsComponentId handle, Scene* scene,
                                          const char* fieldName) {
    Component* component = Resolve(handle, scene);
    if (component == nullptr || fieldName == nullptr || fieldName[0] == '\0') {
        return nullptr;
    }
    const std::string_view field{fieldName};
    if (field == "type") {
        m_LastString = nlohmann::json(std::string{component->TypeName()}).dump();
        return m_LastString.c_str();
    }
    nlohmann::json json = nlohmann::json::object();
    component->ToJson(json);
    if (!json.is_object()) {
        return nullptr;
    }
    const auto it = json.find(field);
    if (it == json.end()) {
        return nullptr;
    }
    m_LastString = it->dump();
    return m_LastString.c_str();
}

bool ComponentAccess::SetField(GsComponentId handle, Scene* scene, const char* fieldName,
                               const char* jsonValue) {
    Component* component = Resolve(handle, scene);
    if (component == nullptr || fieldName == nullptr || jsonValue == nullptr ||
        fieldName[0] == '\0') {
        return false;
    }
    const std::string_view field{fieldName};
    if (field == "type") {
        return false; // 组件类型不可改
    }
    nlohmann::json json = nlohmann::json::object();
    component->ToJson(json);
    if (!json.is_object()) {
        return false;
    }
    // 只允许写组件当前已序列化的字段：拼错字段名直接拒绝，避免"写了没效果"。
    if (json.find(field) == json.end()) {
        return false;
    }
    nlohmann::json value;
    try {
        value = nlohmann::json::parse(jsonValue);
    } catch (const std::exception&) {
        return false;
    }
    json[std::string{field}] = std::move(value);
    return component->FromJson(json);
}

} // namespace gs

#pragma once

#include <string>
#include <string_view>
#include <unordered_map>

#include "core/Types.h"
#include "framework/Entity.h"
#include "scripting/gs_script_api.h"

namespace gs {

class Component;
class Scene;

// ---- ComponentAccess（S5 组件访问协议）--------------------------------------
// 脚本侧 GsComponentId 句柄表 + 组件字段读写协议。
// 设计要点：
//   - 句柄只存 (EntityId, TypeName)，每次使用按当前场景现查组件；实体销毁/组件移除后
//     句柄自动失效（不持有裸 Component*，避免悬垂）。
//   - 字段读写走组件既有的 ToJson/FromJson 契约（全量参数对象），任何实现序列化的
//     组件无需逐个注册字段访问器即可被脚本读写；未知字段拒绝写入，避免静默无效。
//   - 返回的 const char* 指向内部当次缓冲（当帧有效，下一次调用覆盖；托管侧立即复制）。
class ComponentAccess {
public:
    static ComponentAccess& Instance();

    // 清空句柄表（场景切换 / 停播 / 热重载 / 测试清理）。
    void Clear();

    // 获取 (entity, typeName) 组件句柄；实体/组件不存在返回 0。同一对返回稳定句柄。
    [[nodiscard]] GsComponentId Acquire(Scene& scene, EntityId entity, std::string_view typeName);

    [[nodiscard]] bool IsValid(GsComponentId handle, Scene* scene) const;
    // 类型名（内部缓冲，当次有效）；无效句柄返回 nullptr。
    [[nodiscard]] const char* GetTypeNameCStr(GsComponentId handle, Scene* scene);
    // 所属实体（无效句柄返回 0）。
    [[nodiscard]] GsEntityId GetEntityRaw(GsComponentId handle, Scene* scene) const;
    // 字段值 JSON 文本（内部缓冲，当次有效）；字段不存在/无效句柄返回 nullptr。
    [[nodiscard]] const char* GetFieldCStr(GsComponentId handle, Scene* scene,
                                           const char* fieldName);
    // 写入字段（JSON 值文本）；未知字段 / 非法 JSON / FromJson 拒绝返回 false。
    [[nodiscard]] bool SetField(GsComponentId handle, Scene* scene, const char* fieldName,
                                const char* jsonValue);

private:
    struct Entry {
        EntityId entity{};
        std::string typeName;
    };

    [[nodiscard]] Component* Resolve(GsComponentId handle, Scene* scene, Entry** outEntry = nullptr);
    [[nodiscard]] static std::string MakeKey(EntityId entity, std::string_view typeName);

    std::unordered_map<GsComponentId, Entry> m_Entries;
    std::unordered_map<std::string, GsComponentId> m_Lookup;
    GsComponentId m_NextHandle = 1;
    std::string m_LastString;
};

} // namespace gs

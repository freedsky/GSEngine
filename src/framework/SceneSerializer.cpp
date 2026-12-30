#include "framework/SceneSerializer.h"

#include <algorithm>
#include <fstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "core/Log.h"
#include "framework/AmbientLight.h"
#include "framework/Animator.h"
#include "framework/Camera.h"
#include "framework/Components.h"
#include "framework/Light.h"
#include "framework/MeshRenderer.h"
#include "framework/Rotator.h"
#include "framework/Scene.h"
#include "framework/Terrain/Terrain.h"
#include "framework/gui/GuiComponents.h"
#include "framework/gui/UIRoot.h"
#include "framework/physics/CharacterController2D.h"
#include "framework/physics/CharacterController3D.h"
#include "framework/physics/Collider2D.h"
#include "framework/physics/Collider3D.h"
#include "framework/physics/PlatformMover2D.h"
#include "framework/physics/PlatformMover3D.h"
#include "framework/physics/Rigidbody2D.h"
#include "framework/physics/Rigidbody3D.h"
#include "platform/FileSystem.h"
#include "scripting/ScriptComponent.h"

namespace gs {
namespace {

using Json = nlohmann::json;

// ---- JSON 读取小工具 --------------------------------------------------------
// 全部手写类型检查，不用 obj.value(key, default)：
// 后者在类型不符时抛异常，而本工程从 FileSystem 起就用返回值表达失败
// （与 Components.h 的 component_detail 同一套理由）。
// 规则：字段缺失或类型不对 → 用默认值（能加载总比整份存档作废好）。

std::string ReadString(const Json& object, const char* key) {
    const auto it = object.find(key);
    return (it != object.end() && it->is_string()) ? it->get<std::string>() : std::string{};
}

float ReadFloat(const Json& object, const char* key, float fallback) {
    const auto it = object.find(key);
    return (it != object.end() && it->is_number()) ? it->get<float>() : fallback;
}

// 读 vec3：3 元组读 xyz；2 元组合法（v1 存档 / 2D 写法，z 用 fallbackZ 补齐）。
// 类型不符的第三元按缺失处理（容错规则：能加载总比整份作废好）。
glm::vec3 ReadVec3(const Json& object, const char* key, glm::vec3 fallback, float fallbackZ) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_array() || it->size() < 2) {
        return fallback;
    }
    const Json& x = (*it)[0];
    const Json& y = (*it)[1];
    if (!x.is_number() || !y.is_number()) {
        return fallback;
    }
    float z = fallbackZ;
    if (it->size() >= 3 && (*it)[2].is_number()) {
        z = (*it)[2].get<float>();
    }
    return glm::vec3{x.get<float>(), y.get<float>(), z};
}

// 读整数 id：允许有符号写法（"id": 3），但只接受 >= 1 的正数。
bool ReadSerial(const Json& object, const char* key, u32& out) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number_integer()) {
        return false;
    }
    const i64 value = it->get<i64>();
    if (value < 1 || value > static_cast<i64>(0xFFFFFFFFu)) {
        return false;
    }
    out = static_cast<u32>(value);
    return true;
}

// UIRoot 实体引用（targetCamera）编解码：EntityId ⇄ 存档实体序号（1 起；0 = 空）。
u64 PackEntityIdForCodec(EntityId id) noexcept {
    return (static_cast<u64>(id.index) << 32) | static_cast<u64>(id.generation);
}

struct EntityRefCodecState {
    const std::unordered_map<u64, u32>* idToSerial = nullptr;   // 保存：EntityId → 序号
    const std::unordered_map<u32, Entity*>* bySerial = nullptr; // 加载：序号 → 实体
};

u32 UIRootEncodeEntityRef(EntityId id, void* context) {
    if (id.IsNull() || context == nullptr) {
        return 0;
    }
    const auto* state = static_cast<const EntityRefCodecState*>(context);
    if (state->idToSerial == nullptr) {
        return 0;
    }
    const auto it = state->idToSerial->find(PackEntityIdForCodec(id));
    return it != state->idToSerial->end() ? it->second : 0;
}

EntityId UIRootDecodeEntityRef(u32 serial, void* context) {
    if (serial == 0 || context == nullptr) {
        return EntityId{};
    }
    const auto* state = static_cast<const EntityRefCodecState*>(context);
    if (state->bySerial == nullptr) {
        return EntityId{};
    }
    const auto it = state->bySerial->find(serial);
    return it != state->bySerial->end() ? it->second->id : EntityId{};
}

gui::UIRootEntityRefCodec MakeUIRootEntityRefCodec(EntityRefCodecState& state) {
    gui::UIRootEntityRefCodec codec;
    codec.encode = &UIRootEncodeEntityRef;
    codec.decode = &UIRootDecodeEntityRef;
    codec.context = &state;
    return codec;
}

class UIRootEntityRefCodecGuard {
public:
    explicit UIRootEntityRefCodecGuard(const gui::UIRootEntityRefCodec& codec)
        : m_Previous(gui::SetUIRootEntityRefCodec(codec)) {}
    ~UIRootEntityRefCodecGuard() { (void)gui::SetUIRootEntityRefCodec(m_Previous); }
    UIRootEntityRefCodecGuard(const UIRootEntityRefCodecGuard&) = delete;
    UIRootEntityRefCodecGuard& operator=(const UIRootEntityRefCodecGuard&) = delete;

private:
    gui::UIRootEntityRefCodec m_Previous;
};

// 单个实体 → 存档 JSON 项（场景文件 entities[] 单项；世界 cell 的 ENTITIES 片段同构）。
// serial 为片段内序号（1 起）；parentSerial 为片段内父序号（0 = 顶层/片段外父）。
Json BuildEntityJson(const Entity& entity, u32 serial, u32 parentSerial, bool includeRuntimeUid) {
    Json item;
    item["id"] = serial;
    item["name"] = entity.name;
    item["tag"] = entity.tag;
    item["active"] = entity.active;
    if (includeRuntimeUid) {
        // 撤销快照 / 世界实体片段：让重载后的实体找回原来的运行时身份（._uid）。
        item["_uid"] = entity.uid;
    }

    const Transform& transform = entity.transform;
    Json transformJson;
    const glm::vec3 position = transform.GetLocalPosition();
    const glm::vec3 scale = transform.GetLocalScale();
    transformJson["pos"] = {position.x, position.y, position.z};
    // 旋转写出规则（确定性，§3.1）：仅当欧拉 x、y 均为 0 时写 "rot"（绕 z 标量），
    // 否则写 "euler" 三元组（弧度）；两者互斥、读取时同现 euler 优先。
    const glm::vec3 euler = transform.GetLocalEuler();
    if (euler.x == 0.0f && euler.y == 0.0f) {
        transformJson["rot"] = euler.z;
    } else {
        transformJson["euler"] = {euler.x, euler.y, euler.z};
    }
    transformJson["scale"] = {scale.x, scale.y, scale.z};
    transformJson["parent"] = parentSerial;
    item["transform"] = std::move(transformJson);

    Json components = Json::array();
    for (const auto& component : entity.Components()) {
        Json one;
        one["type"] = std::string{component->TypeName()};
        component->ToJson(one); // 组件只写自己的参数，type 由这里加
        components.push_back(std::move(one));
    }
    item["components"] = std::move(components);
    return item;
}

} // namespace

// ---- 组件注册表 -------------------------------------------------------------

// 函数内 static：避免静态初始化顺序问题（跨编译单元的全局对象构造顺序未定义），
// 也避免"注册表在 Save 之前被别的 TU 用掉"。
std::unordered_map<std::string, SceneSerializer::ComponentFactory>&
SceneSerializer::Registry() {
    static std::unordered_map<std::string, ComponentFactory> s_Registry;
    return s_Registry;
}

void SceneSerializer::Register(std::string_view typeName, ComponentFactory factory) {
    Registry()[std::string{typeName}] = std::move(factory);
}

void SceneSerializer::RegisterBuiltinComponents() {
    // 函数内 static 初始化在 C++11 起是线程安全的（magic static），
    // 所以不需要额外加锁；重复调用只做一次注册。
    static const bool s_Registered = [] {
        Register<SpriteRenderer>();
        Register<BoxCollider>();
        Register<CameraTarget>();
        Register<Camera>();
        Register<Animator>();
        Register<MeshRenderer>();
        Register<Terrain>();
        Register<Rotator>();
        Register<Light>();
        Register<AmbientLight>();
        Register<Rigidbody2D>();
        Register<Collider2D>();
        Register<CharacterController2D>();
        Register<PlatformMover2D>();
        Register<Rigidbody3D>();
        Register<Collider3D>();
        Register<CharacterController3D>();
        Register<PlatformMover3D>();
        // 脚本桥组件：固定工厂造空壳，脚本类名由 FromJson 填。
        // 具体脚本类名（type=脚本类名）由 ScriptComponent::RegisterSerializationType 动态登记。
        Register("ScriptComponent", [] { return std::make_unique<ScriptComponent>(); });
        gui::RegisterGuiComponents();
        return true;
    }();
    (void)s_Registered;
}

std::unique_ptr<Component> SceneSerializer::CreateComponent(std::string_view typeName) {
    RegisterBuiltinComponents();
    const auto& registry = Registry();
    const auto it = registry.find(std::string{typeName});
    if (it == registry.end()) {
        return nullptr;
    }
    // 与 LoadFromString 里的工厂调用同一语义：返回空由调用方（或序列化层）跳过。
    return it->second();
}

bool SceneSerializer::HasComponentType(std::string_view typeName) {
    RegisterBuiltinComponents();
    return Registry().find(std::string{typeName}) != Registry().end();
}

std::vector<std::string> SceneSerializer::ComponentTypeNames() {
    RegisterBuiltinComponents();
    const auto& registry = Registry();
    std::vector<std::string> names;
    names.reserve(registry.size());
    for (const auto& [typeName, factory] : registry) {
        (void)factory;
        names.push_back(typeName);
    }
    std::sort(names.begin(), names.end());
    return names;
}

// ---- 保存 -------------------------------------------------------------------

std::string SceneSerializer::SaveToString(const Scene& scene, bool includeRuntimeUid) {
    RegisterBuiltinComponents();

    // 按创建序（Entity::order）升序：存档数组顺序就是"创建顺序"的事实来源。
    // 不能按 id.index 排——槽位 LIFO 复用，重载/删除后新建都会让 index 与逻辑顺序脱节，
    // 每存一次档顺序就翻一次（M3.0 补丁；order 相等只会出现在异常的 0 值上，用 index 兜底成全序）。
    std::vector<const Entity*> entities;
    entities.reserve(scene.EntityCount());
    scene.ForEachEntity([&entities](const Entity& entity) {
        // R2：地形渲染 chunk 是由 Terrain 组件派生的内部实体（tag=terrain_chunk、uid=0），
        // 不序列化、不占场景存档。
        if (entity.tag == "terrain_chunk") {
            return;
        }
        entities.push_back(&entity);
    });
    std::sort(entities.begin(), entities.end(), [](const Entity* a, const Entity* b) {
        if (a->order != b->order) {
            return a->order < b->order;
        }
        return a->id.index < b->id.index;
    });

    // Transform* → 存档序号。Transform 不持有"所属 Entity"的反向指针
    // （M4.2 的设计：层级只管父子，不管归属），所以 parent 的 id 得靠这张表反查。
    std::unordered_map<const Transform*, u32> serialOf;
    std::unordered_map<u64, u32> idToSerial;
    serialOf.reserve(entities.size());
    idToSerial.reserve(entities.size());
    for (usize i = 0; i < entities.size(); ++i) {
        serialOf.emplace(&entities[i]->transform, static_cast<u32>(i + 1));
        idToSerial.emplace(PackEntityIdForCodec(entities[i]->id), static_cast<u32>(i + 1));
    }

    Json root;
    root["version"] = kVersion;
    Json& array = root["entities"] = Json::array();

    EntityRefCodecState codecState;
    codecState.idToSerial = &idToSerial;
    UIRootEntityRefCodecGuard codecGuard(MakeUIRootEntityRefCodec(codecState));

    for (usize i = 0; i < entities.size(); ++i) {
        const Entity& entity = *entities[i];

        u32 parentSerial = 0; // 0 = 没有父（id 从 1 起，所以 0 是安全哨兵）
        if (const Transform* parent = entity.transform.GetParent()) {
            const auto it = serialOf.find(parent);
            if (it != serialOf.end()) {
                parentSerial = it->second;
            } else {
                // 理论上不该发生（父和子都在同一个场景里）。降级成"根节点"
                // 而不是写一个指向不存在的 id，读回来才不会连到空处。
                GS_LOG_WARN("序列化: 实体 '{}' 的父不在本场景，按根节点保存",
                             entity.name);
            }
        }

        array.push_back(BuildEntityJson(entity, static_cast<u32>(i + 1), parentSerial,
                                        includeRuntimeUid));
    }

    // 缩进 2 空格 + 末尾换行：为了人能读、git 能 diff。
    return root.dump(2) + "\n";
}

bool SceneSerializer::Save(const Scene& scene, const std::string& path) {
    const std::string text = SaveToString(scene);

    // 经 FileSystem::WriteText：Windows 下它统一做 UTF-8→宽字符转换，
    // 这样另存为输入中文场景名也能真正落盘（直接 ofstream(std::string) 会按 GBK 乱码/失败）。
    if (!FileSystem::WriteText(path, text)) {
        GS_LOG_ERROR("保存场景失败: {}", path);
        return false;
    }

    GS_LOG_INFO("场景已保存: {}（{} 个实体）", path, scene.EntityCount());
    return true;
}

// ---- 读取 -------------------------------------------------------------------

bool SceneSerializer::LoadFromString(Scene& out, std::string_view text,
                                     std::string* error) {
    RegisterBuiltinComponents();

    // 失败收口：日志 + 可选 error 输出，统一返回 false。
    const auto fail = [error](std::string reason) {
        GS_LOG_ERROR("场景加载失败: {}", reason);
        if (error != nullptr) {
            *error = std::move(reason);
        }
        return false;
    };

    // allow_exceptions = false：语法错误返回 discarded 值而不是抛异常
    // （与 TextureAtlas / InputAction 的写法一致）。
    const std::string buffer(text);
    const Json root = Json::parse(buffer, nullptr, false);
    if (root.is_discarded()) {
        return fail("JSON 语法错误");
    }
    if (!root.is_object()) {
        return fail("根节点不是对象");
    }

    // 版本先校验：不认识的版本一律拒绝，绝不"猜字段"——字段含义可能已经变了，
    // 猜出来的场景比加载失败更难查。
    const auto versionIt = root.find("version");
    if (versionIt == root.end() || !versionIt->is_number_integer()) {
        return fail("缺少整数 \"version\" 字段");
    }
    const i64 version = versionIt->get<i64>();
    if (version != kVersion && version != kMinSupportedVersion) {
        return fail("不认识的存档版本 " + std::to_string(version) + "（本引擎支持 " +
                    std::to_string(kMinSupportedVersion) + "、" + std::to_string(kVersion) +
                    "）");
    }

    const auto entitiesIt = root.find("entities");
    if (entitiesIt == root.end() || !entitiesIt->is_array()) {
        return fail("缺少 \"entities\" 数组");
    }

    // ---- 以上全是"整份存档不可信"的检查，失败时 out 一个字节都没动过 ----
    // 从这里开始才清空并填充；之后的失败按容错规则逐个跳过。
    usize loaded = 0;
    usize skippedComponents = 0;
    LoadEntityItems(out, *entitiesIt, true, &loaded, &skippedComponents);

    GS_LOG_INFO("场景已加载: {} 个实体{}", loaded,
                 skippedComponents > 0
                     ? "（跳过 " + std::to_string(skippedComponents) + " 个组件）"
                     : "");
    return true;
}

void SceneSerializer::LoadEntityItems(Scene& out, const Json& entitiesIt, bool clearFirst,
                                      usize* loadedOut, usize* skippedOut) {
    if (clearFirst) {
        out.Clear();
    }

    std::unordered_map<u32, Entity*> bySerial;
    // 父关系留到第三遍：父可能排在子后面，边读边建会漏。
    std::vector<std::pair<Entity*, u32>> pendingParents;
    // "_uid" 去重表：撤销快照里重复的 uid 会让撤销命令找错实体，重复者丢弃原值；
    // 追加加载（世界实体片段）时先放入场景已有 uid，冲突者同样丢弃原值。
    std::unordered_set<u64> usedUids;
    if (!clearFirst) {
        out.ForEachEntity([&usedUids](const Entity& entity) {
            if (entity.uid != 0) {
                usedUids.insert(entity.uid);
            }
        });
    }

    struct LoadedItem {
        const Json* item = nullptr;
        Entity* entity = nullptr;
    };
    std::vector<LoadedItem> items;
    items.reserve(entitiesIt.size());

    usize loaded = 0;
    usize skippedComponents = 0;

    // 第一遍：创建全部实体并登记 id/uid/active。
    // 先建齐实体表，组件反序列化时实体引用（UIRoot.targetCamera）才能按存档序号解析。
    for (const Json& item : entitiesIt) {
        if (!item.is_object()) {
            GS_LOG_WARN("序列化: entities 里有一项不是对象，已跳过");
            continue;
        }

        u32 serial = 0;
        if (!ReadSerial(item, "id", serial)) {
            GS_LOG_WARN("序列化: 实体缺少合法 id（需 >= 1 的整数），已跳过");
            continue;
        }

        Entity& entity = out.CreateEntity(ReadString(item, "name"), ReadString(item, "tag"));
        // CreateEntity 已自动分配一个 uid；先占位，避免后面的 _uid（混合快照）撞上它。
        usedUids.insert(entity.uid);

        // 撤销快照的瞬时字段 "_uid"：还原运行时身份（普通场景文件没有该字段，保持自动分配）。
        const auto uidIt = item.find("_uid");
        if (uidIt != item.end() && uidIt->is_number_integer()) {
            const long long rawUid = uidIt->get<long long>();
            if (rawUid == 0) {
                // M16.4：宿主内部实体（世界 cell 根 / 地形子实体）显式写 "_uid": 0 表示
                // "不占 uid 空间"；保持 0 且不进入去重表（FindByUid(0) 恒不命中）。
                usedUids.erase(entity.uid);
                entity.uid = 0;
            } else {
                const u64 uid = rawUid > 0 ? static_cast<u64>(rawUid) : 0;
                if (uid >= 1 && (uid == entity.uid || usedUids.insert(uid).second)) {
                    if (uid != entity.uid) {
                        usedUids.erase(entity.uid); // 释放自动分配的占位，改用快照里的原值
                        entity.uid = uid;
                    }
                    out.ReserveUid(uid);
                } else {
                    GS_LOG_WARN("序列化: 实体 '{}' 的 _uid {} 非法或重复，已改用新 uid", entity.name,
                                rawUid);
                }
            }
        }

        const auto activeIt = item.find("active");
        if (activeIt != item.end() && activeIt->is_boolean()) {
            entity.active = activeIt->get<bool>();
        }

        if (!bySerial.emplace(serial, &entity).second) {
            GS_LOG_WARN("序列化: 实体 id {} 重复，后者不参与父子关系", serial);
        }
        items.push_back(LoadedItem{&item, &entity});
        ++loaded;
    }

    // 第二遍：写入 transform 与组件。组件 FromJson 期间安装实体引用编解码上下文（序号 → EntityId）。
    {
        EntityRefCodecState codecState;
        codecState.bySerial = &bySerial;
        UIRootEntityRefCodecGuard codecGuard(MakeUIRootEntityRefCodec(codecState));

        for (const LoadedItem& entry : items) {
            const Json& item = *entry.item;
            Entity& entity = *entry.entity;

            const auto transformIt = item.find("transform");
            if (transformIt != item.end() && transformIt->is_object()) {
                // v1/v2 通用读取：pos/scale 允许 2 元组或 3 元组（2 元组时 z 补 0 / 1）。
                // 旋转：v2 起支持 "euler"（三轴，弧度）与 "rot"（仅绕 z，标量）互斥写法；
                // 同现时 euler 优先（§3.1）；euler 形态非法时告警并回落到 rot。
                entity.transform.SetLocalPosition(
                    ReadVec3(*transformIt, "pos", glm::vec3{0.0f, 0.0f, 0.0f}, 0.0f));
                const auto eulerIt = transformIt->find("euler");
                bool hasEuler = false;
                if (eulerIt != transformIt->end()) {
                    if (eulerIt->is_array() && eulerIt->size() >= 3 && (*eulerIt)[0].is_number() &&
                        (*eulerIt)[1].is_number() && (*eulerIt)[2].is_number()) {
                        entity.transform.SetLocalEuler(glm::vec3{(*eulerIt)[0].get<float>(),
                                                                 (*eulerIt)[1].get<float>(),
                                                                 (*eulerIt)[2].get<float>()});
                        hasEuler = true;
                    } else {
                        GS_LOG_WARN("序列化: 实体 '{}' 的 euler 不是 3 个数字，已忽略（回落到 rot）",
                                    entity.name);
                    }
                }
                if (!hasEuler) {
                    entity.transform.SetLocalRotation(ReadFloat(*transformIt, "rot", 0.0f));
                }
                entity.transform.SetLocalScale(
                    ReadVec3(*transformIt, "scale", glm::vec3{1.0f, 1.0f, 1.0f}, 1.0f));

                u32 parentSerial = 0;
                if (ReadSerial(*transformIt, "parent", parentSerial)) {
                    pendingParents.emplace_back(&entity, parentSerial);
                }
            }

            const auto componentsIt = item.find("components");
            if (componentsIt != item.end() && componentsIt->is_array()) {
                for (const Json& one : *componentsIt) {
                    if (!one.is_object()) {
                        continue;
                    }
                    const std::string typeName = ReadString(one, "type");
                    if (typeName.empty()) {
                        GS_LOG_WARN("序列化: 组件缺少 \"type\" 字符串，已跳过");
                        ++skippedComponents;
                        continue;
                    }

                    const auto& registry = Registry();
                    const auto factoryIt = registry.find(typeName);
                    if (factoryIt == registry.end()) {
                        // 未知组件不是错误：旧引擎读新存档、或插件组件缺失时，
                        // 其余内容照样能用。跳过 + 一条告警即可。
                        GS_LOG_WARN("序列化: 未知组件 '{}'，已跳过", typeName);
                        ++skippedComponents;
                        continue;
                    }

                    std::unique_ptr<Component> component = factoryIt->second();
                    if (component == nullptr) {
                        GS_LOG_WARN("序列化: 组件 '{}' 的工厂返回空，已跳过", typeName);
                        ++skippedComponents;
                        continue;
                    }
                    if (!component->FromJson(one)) {
                        GS_LOG_WARN("序列化: 组件 '{}' 数据非法，已跳过", typeName);
                        ++skippedComponents;
                        continue;
                    }
                    // OnAttach 由 Add 负责调用（与 Add<T> 模板版同一语义）。
                    entity.Add(std::move(component));
                }
            }
        }
    }

    // 第三遍：建父子关系。SetParent 内部会拒绝成环与自环，这里只负责查表。
    for (const auto& [child, parentSerial] : pendingParents) {
        const auto it = bySerial.find(parentSerial);
        if (it == bySerial.end()) {
            GS_LOG_WARN("序列化: 实体 '{}' 的父 id {} 不存在，按根节点处理",
                         child->name, parentSerial);
            continue;
        }
        if (it->second == child) {
            GS_LOG_WARN("序列化: 实体 '{}' 的父指向自己，已忽略", child->name);
            continue;
        }
        child->transform.SetParent(&it->second->transform);
    }

    if (loadedOut != nullptr) {
        *loadedOut = loaded;
    }
    if (skippedOut != nullptr) {
        *skippedOut = skippedComponents;
    }
}

std::string SceneSerializer::SaveEntityFragment(const Scene& scene,
                                                const std::vector<EntityId>& entityIds) {
    RegisterBuiltinComponents();

    std::vector<const Entity*> entities;
    entities.reserve(entityIds.size());
    for (const EntityId id : entityIds) {
        if (const Entity* entity = scene.Find(id); entity != nullptr) {
            entities.push_back(entity);
        }
    }
    // 与整场保存同一排序口径：创建序升序（order 相等时以槽位兜底成全序）。
    std::sort(entities.begin(), entities.end(), [](const Entity* a, const Entity* b) {
        if (a->order != b->order) {
            return a->order < b->order;
        }
        return a->id.index < b->id.index;
    });
    entities.erase(std::unique(entities.begin(), entities.end()), entities.end());

    // 仅片段内实体参与 parent 序号映射：父不在片段内（如 cell 根）→ 写 0（顶层）。
    std::unordered_map<const Transform*, u32> serialOf;
    std::unordered_map<u64, u32> idToSerial;
    serialOf.reserve(entities.size());
    idToSerial.reserve(entities.size());
    for (usize i = 0; i < entities.size(); ++i) {
        serialOf.emplace(&entities[i]->transform, static_cast<u32>(i + 1));
        idToSerial.emplace(PackEntityIdForCodec(entities[i]->id), static_cast<u32>(i + 1));
    }

    Json root;
    root["version"] = kVersion;
    Json& array = root["entities"] = Json::array();
    EntityRefCodecState codecState;
    codecState.idToSerial = &idToSerial;
    UIRootEntityRefCodecGuard codecGuard(MakeUIRootEntityRefCodec(codecState));
    for (usize i = 0; i < entities.size(); ++i) {
        const Entity& entity = *entities[i];
        u32 parentSerial = 0;
        if (const Transform* parent = entity.transform.GetParent()) {
            const auto it = serialOf.find(parent);
            if (it != serialOf.end()) {
                parentSerial = it->second;
            }
        }
        array.push_back(
            BuildEntityJson(entity, static_cast<u32>(i + 1), parentSerial, /*includeRuntimeUid=*/true));
    }
    return root.dump(2) + "\n";
}

bool SceneSerializer::LoadEntityFragment(Scene& scene, std::string_view json, usize* loadedOut,
                                         std::string* error) {
    RegisterBuiltinComponents();

    const auto fail = [error](std::string reason) {
        GS_LOG_ERROR("实体片段加载失败: {}", reason);
        if (error != nullptr) {
            *error = std::move(reason);
        }
        return false;
    };
    if (error != nullptr) {
        error->clear();
    }

    const std::string buffer(json);
    const Json root = Json::parse(buffer, nullptr, false);
    if (root.is_discarded()) {
        return fail("JSON 语法错误");
    }
    if (!root.is_object()) {
        return fail("根节点不是对象");
    }
    const auto versionIt = root.find("version");
    if (versionIt == root.end() || !versionIt->is_number_integer()) {
        return fail("缺少整数 \"version\" 字段");
    }
    const i64 version = versionIt->get<i64>();
    if (version != kVersion && version != kMinSupportedVersion) {
        return fail("不认识的片段版本 " + std::to_string(version) + "（本引擎支持 " +
                    std::to_string(kMinSupportedVersion) + "、" + std::to_string(kVersion) + "）");
    }
    const auto entitiesIt = root.find("entities");
    if (entitiesIt == root.end() || !entitiesIt->is_array()) {
        return fail("缺少 \"entities\" 数组");
    }

    // 以上失败时 scene 一个字节都没动；这里开始追加（不清空场景）。
    usize loaded = 0;
    usize skippedComponents = 0;
    LoadEntityItems(scene, *entitiesIt, /*clearFirst=*/false, &loaded, &skippedComponents);
    if (loadedOut != nullptr) {
        *loadedOut = loaded;
    }
    GS_LOG_INFO("实体片段已加载: {} 个实体{}", loaded,
                 skippedComponents > 0
                     ? "（跳过 " + std::to_string(skippedComponents) + " 个组件）"
                     : "");
    return true;
}

bool SceneSerializer::Load(Scene& out, const std::string& path) {
    const auto text = FileSystem::ReadText(path);
    if (!text.has_value()) {
        // ReadText 已经记了具体原因（打开失败 / 读失败），这里补一句上下文即可。
        GS_LOG_ERROR("加载场景失败: {}", path);
        return false;
    }

    std::string error;
    if (!LoadFromString(out, *text, &error)) {
        return false; // 具体原因已由 LoadFromString 记录
    }

    GS_LOG_INFO("场景已加载: {} → {} 个实体", path, out.EntityCount());
    return true;
}

} // namespace gs

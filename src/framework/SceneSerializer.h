#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "framework/Component.h"
#include "framework/Entity.h"

namespace gs {

class Scene;

// ---- SceneSerializer --------------------------------------------------------
// 场景 ⇄ JSON 文本。当前写出格式 version 2（M8.1 起）：
//
//   {
//     "version": 2,
//     "entities": [
//       { "id": 1, "name": "player", "tag": "player", "active": true,
//         "transform": { "pos": [160,120,0], "rot": 0, "scale": [1,1,1], "parent": 0 },
//         "components": [ { "type": "SpriteRenderer", ... } ] }
//     ]
//   }
//
// 版本兼容：
//   - 写出恒为 kVersion = 2；
//   - 读取接受 version 1 与 2：v1 的 transform 是 2 元组（pos/scale）+ rot 标量，
//     读取时 pos.z 补 0、scale.z 补 1；v2 的 2 元组同样合法（向上兼容 2D 写法）；
//   - version 字段缺失 / 非整数 / 不在 {1,2} 内 → 整份拒绝（不猜字段，out 保持原样）。
//
// 四条规则（计划 M4.6，M8 延续不放松）：
//   1. version 必须存在且认识；不认识 → 报错拒绝，不猜。
//   2. 未知组件 → 警告 + 跳过，不阻塞整个场景（旧存档遇到新组件不该全废）。
//   3. parent 存实体 id，**加载后二次遍历**建立父子关系（父可能排在子后面）。
//   4. 保存前按创建序（Entity::order）排序 → 两次保存的文本可比对（便于 diff / 版本管理）。
//      写出确定性（M8.3 起）：欧拉 x、y 精确为 0 时写 "rot"（绕 z 标量），否则写 "euler"
//      三元组（弧度），两者互斥；读取时 euler 优先，euler 非法时告警并回落 rot。
//
// 关于 id 的语义（重要）：
//   存档里的 id 是**文本内的序号**（按创建序编号，1 起），不是运行时
//   的 Handle.index。这样存档文本紧凑稳定（1..n 无空洞），加载后按文件数组顺序
//   重新创建实体（order 还原为 1..n），由 SlotMap 重新分配真实句柄，二者解耦。0 表示"没有父"。
//
// 组件分发用注册表 + 工厂：加新组件 = Register<T>() 一行，序列化层不认识任何
// 具体字段（字段由组件自己的 ToJson/FromJson 负责）。
class SceneSerializer {
public:
    using ComponentFactory = std::function<std::unique_ptr<Component>()>;

    // 当前写出格式版本；读取同时接受 kMinSupportedVersion..kVersion。
    static constexpr int kVersion = 2;
    static constexpr int kMinSupportedVersion = 1;

    // ---- 组件注册 ----

    // 注册"类型名 → 工厂"。同名重复注册以最后一次为准（便于测试替换）。
    static void Register(std::string_view typeName, ComponentFactory factory);

    // 用 T::TypeName() 作键。要求 T 可默认构造（从 JSON 建实例后由 FromJson 填字段）。
    template <class T>
    static void Register() {
        static_assert(std::is_base_of_v<Component, T>, "Register<T> 的 T 必须是 Component 子类");
        static_assert(std::is_default_constructible_v<T>, "组件工厂需要默认构造");
        // 用临时实例取类型名：TypeName() 已经是权威来源，若再要求组件声明一个
        // 静态类型名常量就有了两份真相，改名时迟早漏改一处。
        const std::string typeName{T{}.TypeName()};
        Register(typeName, [] { return std::make_unique<T>(); });
    }

    // 内置组件（SpriteRenderer / BoxCollider / CameraTarget / Animator）。
    // Save/Load 内部会自动确保注册过，调用方不需要手动调。
    static void RegisterBuiltinComponents();

    // 按类型名造一个默认实例（未注册 / 工厂返回空时给 nullptr）。
    // 供"添加组件"菜单用：与场景加载使用同一张注册表，避免两份类型清单分叉。
    [[nodiscard]] static std::unique_ptr<Component> CreateComponent(std::string_view typeName);

    // 已注册的类型名列表（按字典序）。包含通过 Register<T>() 追加的插件组件。
    [[nodiscard]] static std::vector<std::string> ComponentTypeNames();

    // 某个类型名是否已在注册表中（S4.3 动态注册脚本类时做内置名冲突检测）。
    [[nodiscard]] static bool HasComponentType(std::string_view typeName);

    // ---- 存 / 读 ----

    // 保存到文件。打不开文件 → false（日志里有原因）。
    [[nodiscard]] static bool Save(const Scene& scene, const std::string& path);

    // 从文件加载到 out。
    // **失败时 out 保持原样**：文件读不到 / JSON 语法错 / version 不认识，
    // 这几种失败都发生在清空 out 之前——不会留下半个场景。
    // 只有进入填充阶段才 Clear()，那时的失败按"容错"规则逐个跳过。
    [[nodiscard]] static bool Load(Scene& out, const std::string& path);

    // ---- 文本版（单测不落盘用；Save/Load 内部也走这两个） ----

    // includeRuntimeUid：撤销/重做用的整场景快照传 true，给每个实体多写一个瞬时字段
    // "_uid"（Entity::uid，运行时身份）；普通存档保持 false，文件格式不变。
    // 读取端始终认 "_uid"：合法且不重复就还原到 Entity::uid（场景重载后撤销命令仍能
    // 按 uid 找回同一实体）；缺失 / 非法 / 重复则保留自动分配的新 uid。
    [[nodiscard]] static std::string SaveToString(const Scene& scene,
                                                  bool includeRuntimeUid = false);

    // error 非空时写入失败原因（中文短句，供上层日志/测试断言）。
    [[nodiscard]] static bool LoadFromString(Scene& out, std::string_view text,
                                             std::string* error = nullptr);

    // ---- 世界 cell 实体片段（M16.1，供 CellPackage 的 ENTITIES 段使用）----
    // 片段与场景文件同格式（{"version":2,"entities":[...]}），只是仅含给定实体：
    //   - 每项恒带 "_uid"（WorldHost 按 uid 认领/重挂）；
    //   - "transform.parent" 为片段内序号（1 起），0 = 顶层（挂载时由 WorldHost 指向 cell 根，
    //     父不在片段内的也按 0 写出）；
    //   - 顺序按创建序（Entity::order）规范化，输入 entityIds 次序不影响输出（确定性）。
    [[nodiscard]] static std::string SaveEntityFragment(const Scene& scene,
                                                        const std::vector<EntityId>& entityIds);

    // 把实体片段**追加**进 scene（不清空场景）：
    //   - 保留 _uid（经 Scene::ReserveUid；与场景已有 uid 冲突时告警并改用新 uid）；
    //   - parent 第二遍绑定到片段内实体（片段外父不追）；
    //   - 失败（语法错 / 版本不认识 / 缺 entities）时 scene 保持原样并返回 false。
    // loadedOut 可空。
    [[nodiscard]] static bool LoadEntityFragment(Scene& scene, std::string_view json,
                                                 usize* loadedOut = nullptr,
                                                 std::string* error = nullptr);

private:
    // 类型名 → 工厂表。函数内 static（见 .cpp）：避免静态初始化顺序问题。
    static std::unordered_map<std::string, ComponentFactory>& Registry();

    // 把实体 JSON 数组填入 out 的公共实现（LoadFromString 清空后调用；LoadEntityFragment 追加调用）。
    // clearFirst=true：先 out.Clear()（整场加载）；false：保留现有实体，预置已有 uid 去重表。
    static void LoadEntityItems(Scene& out, const nlohmann::json& entitiesArray, bool clearFirst,
                                usize* loadedOut, usize* skippedOut);
};

} // namespace gs

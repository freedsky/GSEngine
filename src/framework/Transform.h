#pragma once

#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"

namespace eva {

// ---- Transform --------------------------------------------------------------
// 2D 变换层级：local（位置/旋转/缩放）→ world（父链组合后的结果）。
//
// 为什么 Transform 不是组件（M4.3）：它是实体的**固有属性**——没有"没有位置的
// 实体"，层级关系（parent/children）也要挂在它上面。做成组件会把"父是谁"
// 的序列化和层级维护复杂化，收益为零。
//
// 更新策略：**惰性递归**。查询 WorldMatrix() 时若脏，先确保父级已更新
// （递归触发父的 WorldMatrix），再组合自己的世界矩阵。
// "父先于子更新"的正确顺序由调用链天然保证，不依赖场景按正确次序遍历——
// 按"实体数组顺序遍历 + 直接 world = parent.world * local"的错误做法会
// 表现为"子物体随机漂移，时好时坏"（父节点可能排在子节点后面）。
//
// 脏标记：SetLocal* / SetParent 置脏并**递归标记整棵子树**（父变了，
// 所有后代的世界矩阵全部过期）。清除只发生在真正重算时——所以修改一次
// 父节点后整棵子树各重算一次，之后每帧查询全部复用缓存。
//
// RecomputeCount：每次实际重算 +1，测试用来断言"只重算一次"，
// 运行时也可做 HUD 诊断（重算次数异常膨胀 = 脏标记失效）。
class Transform {
public:
    // ---- 局部属性（修改即置脏整棵子树） ----

    void SetLocalPosition(glm::vec2 position);
    void SetLocalRotation(float radians); // 绕 z 轴；y 向下坐标系里正值 = 屏幕顺时针
    void SetLocalScale(glm::vec2 scale);

    [[nodiscard]] glm::vec2 GetLocalPosition() const noexcept { return m_LocalPosition; }
    [[nodiscard]] float GetLocalRotation() const noexcept { return m_Rotation; }
    [[nodiscard]] glm::vec2 GetLocalScale() const noexcept { return m_Scale; }

    // ---- 层级 ----

    // 挂到新父节点下（nullptr = 置根）。自动从旧父的 children 摘除。
    // 拒绝把节点挂到自己的后代下面（成环），拒绝挂到自己下面。
    // 注意：SetParent 不保留世界坐标——local 不变，世界坐标随新父走。
    void SetParent(Transform* newParent);

    [[nodiscard]] Transform* GetParent() noexcept { return m_Parent; }
    [[nodiscard]] const Transform* GetParent() const noexcept { return m_Parent; }
    [[nodiscard]] const std::vector<Transform*>& GetChildren() const noexcept {
        return m_Children;
    }

    [[nodiscard]] bool IsRoot() const noexcept { return m_Parent == nullptr; }

    // ---- 世界结果 ----

    // 世界矩阵。触发惰性重算（只在脏时），其余时候返回缓存。
    [[nodiscard]] const glm::mat4& WorldMatrix();

    // 世界坐标（世界矩阵的平移分量）。2D 场景下足够，避免暴露整矩阵。
    [[nodiscard]] glm::vec2 WorldPosition() {
        const glm::mat4& world = WorldMatrix();
        return glm::vec2{world[3].x, world[3].y};
    }

    // 世界旋转角（弧度，绕 z）。用于渲染：父旋转 30°、子无旋转时，
    // 子精灵画出来必须是转了 30° 的——只读 local 旋转会画错。
    // 从世界矩阵提取 atan2(m[1][0], m[0][0])；非均匀缩放 + 旋转时分解
    // 不唯一，这里是"最合理"的近似（均匀缩放下精确）。
    [[nodiscard]] float WorldRotation() {
        const glm::mat4& world = WorldMatrix();
        return glm::atan(world[1][0], world[0][0]);
    }

    // 世界缩放（x/y 各轴）。取世界矩阵两个基向量的长度：
    // 父放大 2×、子无缩放时，子精灵画出来必须是 2× 的。
    [[nodiscard]] glm::vec2 WorldScale() {
        const glm::mat4& world = WorldMatrix();
        return glm::vec2{glm::length(glm::vec2{world[0].x, world[0].y}),
                         glm::length(glm::vec2{world[1].x, world[1].y})};
    }

    // 从本节点起递归确保整棵子树的世界矩阵是最新的。
    // 场景可以在每帧渲染前对每个根调用一次；不调用也正确（查询时惰性补算）。
    void UpdateWorldRecursive();

    [[nodiscard]] u64 RecomputeCount() const noexcept { return m_RecomputeCount; }

private:
    void MarkDirtyRecursive();
    void EnsureWorld(); // 确保自己的世界矩阵是最新的（不递归子树）
    [[nodiscard]] glm::mat4 LocalMatrix() const;

    glm::vec2 m_LocalPosition{0.0f, 0.0f};
    float m_Rotation = 0.0f;
    glm::vec2 m_Scale{1.0f, 1.0f};

    Transform* m_Parent = nullptr;
    std::vector<Transform*> m_Children; // 非拥有：Transform 由 Entity/场景拥有

    glm::mat4 m_World{1.0f}; // 单位阵起步：默认 local 的世界就是原点
    bool m_Dirty = true;     // 初始脏：首次查询必然重算一次
    u64 m_RecomputeCount = 0;
};

} // namespace eva

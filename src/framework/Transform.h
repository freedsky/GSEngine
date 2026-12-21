#pragma once

#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "core/Types.h"

namespace gs {

// ---- Transform --------------------------------------------------------------
// 变换层级（M8：3D）：local（位置/旋转/缩放）→ world（父链组合后的结果）。
// 位置/缩放为 vec3，旋转为四元数（M8.3 升维）——
// 2D 调用点经 vec2 重载、SetLocalRotation(float) 绕 z 重载与 xy 便利读取保持原语义
// （z = 0 / 1，旋转仅绕 z）。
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

    // 2D 便利重载：z 取 0（位置） / 1（缩放）。主要给 2D 精灵与旧调用点用。
    void SetLocalPosition(glm::vec2 position);
    void SetLocalPosition(glm::vec3 position);

    // 局部旋转（内部存四元数，归一化）：
    //   SetLocalRotation(float)  绕 z 轴便捷重载（2D 习惯：y 向下坐标系里正值 = 屏幕顺时针，
    //                            与 LocalMatrix 的 glm::rotate(θ, +z) 同向）；
    //   SetLocalRotation(quat)   3D 任意旋转（归一化后存储）；
    //   SetLocalEuler(vec3)      欧拉角（弧度）：x = pitch、y = yaw、z = roll，
    //                            重建顺序 q = Y(yaw) * X(pitch) * Z(roll)；
    //                            与 GetLocalEuler() 严格互逆（万向节死锁时约定 roll = 0）。
    void SetLocalRotation(float radians);
    void SetLocalRotation(const glm::quat& rotation);
    void SetLocalEuler(const glm::vec3& eulerRadians);
    void SetLocalScale(glm::vec2 scale);
    void SetLocalScale(glm::vec3 scale);

    [[nodiscard]] const glm::vec3& GetLocalPosition() const noexcept { return m_LocalPosition; }
    // 绕 z 的角度（弧度）。纯 z 旋转时等于设定值；含 x/y 分量时返回欧拉角 z 分量（roll）。
    [[nodiscard]] float GetLocalRotation() const;
    // 局部旋转四元数（拷贝复制/3D 交换用）。
    [[nodiscard]] const glm::quat& GetLocalQuat() const noexcept { return m_Rotation; }
    // 欧拉角（弧度）：(pitch, yaw, roll)。
    // 由 SetLocalEuler / SetLocalRotation(float) 直接写入时返回原值（精确、可逐字节往返）；
    // 由 SetLocalRotation(quat) 改写后按 YXZ 顺序从四元数分解（与 SetLocalEuler 互逆）。
    // 纯 z 旋转恒为精确的 (0, 0, θ)，序列化据此决定写 "rot" 还是 "euler"（M8.4：缓存保证
    // euler 多轴实体「加载→保存」文本幂等，PlayMode 快照回滚逐字节一致）。
    [[nodiscard]] glm::vec3 GetLocalEuler() const;
    [[nodiscard]] const glm::vec3& GetLocalScale() const noexcept { return m_Scale; }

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

    // 世界坐标（xy）。2D 场景下足够；需要 z 时用 WorldPosition3D。
    [[nodiscard]] glm::vec2 WorldPosition() {
        const glm::mat4& world = WorldMatrix();
        return glm::vec2{world[3].x, world[3].y};
    }

    // 世界坐标（xyz，世界矩阵的平移分量）。3D 拾取 / Inspector / 存档换算用。
    [[nodiscard]] glm::vec3 WorldPosition3D() {
        const glm::mat4& world = WorldMatrix();
        return glm::vec3{world[3].x, world[3].y, world[3].z};
    }

    // 世界旋转角（弧度，绕 z）。用于渲染：父旋转 30°、子无旋转时，
    // 子精灵画出来必须是转了 30° 的——只读 local 旋转会画错。
    //
    // 提取公式 atan2(world[0][1], world[0][0])：glm 列主序下
    // world[0][1] = +sinθ、world[0][0] = cosθ，返回与 LocalMatrix 正向一致的 +θ
    // （y 向下坐标系里正值 = 屏幕顺时针，与 SetLocalRotation 的约定同向）。
    // 非均匀缩放 + 旋转时分解不唯一，这里是"最合理"的近似（均匀缩放下精确）。
    [[nodiscard]] float WorldRotation() {
        const glm::mat4& world = WorldMatrix();
        return glm::atan(world[0][1], world[0][0]);
    }

    // 世界缩放（x/y 各轴，精灵尺寸语义）。取世界矩阵两个基向量的长度：
    // 父放大 2×、子无缩放时，子精灵画出来必须是 2× 的。
    [[nodiscard]] glm::vec2 WorldScale() {
        const glm::mat4& world = WorldMatrix();
        return glm::vec2{glm::length(glm::vec2{world[0].x, world[0].y}),
                         glm::length(glm::vec2{world[1].x, world[1].y})};
    }

    // 世界缩放（xyz 三轴基向量长度）。3D 网格尺寸 / 包围盒用。
    [[nodiscard]] glm::vec3 WorldScale3D() {
        const glm::mat4& world = WorldMatrix();
        return glm::vec3{glm::length(glm::vec3{world[0]}), glm::length(glm::vec3{world[1]}),
                         glm::length(glm::vec3{world[2]})};
    }

    // 从本节点起递归确保整棵子树的世界矩阵是最新的。
    // 场景可以在每帧渲染前对每个根调用一次；不调用也正确（查询时惰性补算）。
    void UpdateWorldRecursive();

    [[nodiscard]] u64 RecomputeCount() const noexcept { return m_RecomputeCount; }

private:
    void MarkDirtyRecursive();
    void EnsureWorld(); // 确保自己的世界矩阵是最新的（不递归子树）
    [[nodiscard]] glm::mat4 LocalMatrix() const;

    glm::vec3 m_LocalPosition{0.0f, 0.0f, 0.0f};
    glm::quat m_Rotation{1.0f, 0.0f, 0.0f, 0.0f}; // 单位四元数（w, x, y, z）
    // 欧拉角缓存：仅当最近一次旋转写入来自 SetLocalEuler / SetLocalRotation(float) 时有效；
    // SetLocalRotation(quat) 会失效（GetLocalEuler 再分解一次并回填）。
    // 目的：euler 多轴实体保存→加载→再保存时浮点末位不漂移（M8.4 全链路验收发现）。
    mutable glm::vec3 m_LocalEuler{0.0f, 0.0f, 0.0f};
    mutable bool m_HasEulerCache = true;
    glm::vec3 m_Scale{1.0f, 1.0f, 1.0f};

    Transform* m_Parent = nullptr;
    std::vector<Transform*> m_Children; // 非拥有：Transform 由 Entity/场景拥有

    glm::mat4 m_World{1.0f}; // 单位阵起步：默认 local 的世界就是原点
    bool m_Dirty = true;     // 初始脏：首次查询必然重算一次
    u64 m_RecomputeCount = 0;
};

} // namespace gs

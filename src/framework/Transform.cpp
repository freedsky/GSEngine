#include "framework/Transform.h"

#include <algorithm>
#include <cmath>

// glm::translate / rotate / scale 是 gtc 扩展函数，不在核心 glm.hpp 里——
// 忘了这一行的话会报"不是 glm 的成员"。mat4_cast / angleAxis 同理。
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

namespace gs {

// ---- 局部属性（修改即置脏整棵子树） ----

// 2D 便利重载：z 取 0（位置）/ 1（缩放），与升维前行为一致。
void Transform::SetLocalPosition(glm::vec2 position) {
    SetLocalPosition(glm::vec3{position.x, position.y, 0.0f});
}

void Transform::SetLocalPosition(glm::vec3 position) {
    m_LocalPosition = position;
    MarkDirtyRecursive();
}

// 绕 z 便捷重载：四元数 (0, 0, sin(θ/2), cos(θ/2))，与旧实现
// glm::rotate(mat4, θ, +z) 同向（y 向下坐标系里正值 = 屏幕顺时针）。
void Transform::SetLocalRotation(float radians) {
    m_Rotation = glm::angleAxis(radians, glm::vec3{0.0f, 0.0f, 1.0f});
    // 同步欧拉缓存：纯 z 旋转的分解结果恒为精确的 (0, 0, θ)，直接写缓存保住 θ 的原始位。
    m_LocalEuler = glm::vec3{0.0f, 0.0f, radians};
    m_HasEulerCache = true;
    MarkDirtyRecursive();
}

void Transform::SetLocalRotation(const glm::quat& rotation) {
    m_Rotation = glm::normalize(rotation);
    // 任意四元数可能含多轴旋转：欧拉缓存失效，GetLocalEuler 时再按 YXZ 分解并回填。
    m_HasEulerCache = false;
    MarkDirtyRecursive();
}

// 欧拉角重建：q = Y(yaw) * X(pitch) * Z(roll)，与 GetLocalEuler 的 YXZ 分解严格互逆。
void Transform::SetLocalEuler(const glm::vec3& eulerRadians) {
    const glm::quat qYaw = glm::angleAxis(eulerRadians.y, glm::vec3{0.0f, 1.0f, 0.0f});
    const glm::quat qPitch = glm::angleAxis(eulerRadians.x, glm::vec3{1.0f, 0.0f, 0.0f});
    const glm::quat qRoll = glm::angleAxis(eulerRadians.z, glm::vec3{0.0f, 0.0f, 1.0f});
    m_Rotation = glm::normalize(qYaw * qPitch * qRoll);
    // 直接记录输入的欧拉角：多轴时四元数→矩阵→atan2/asin 分解会有末位浮点误差，
    // 缓存原值可让序列化写出与读入逐字节一致（M8.4）。
    m_LocalEuler = eulerRadians;
    m_HasEulerCache = true;
    MarkDirtyRecursive();
}

float Transform::GetLocalRotation() const {
    return GetLocalEuler().z;
}

glm::vec3 Transform::GetLocalEuler() const {
    if (m_HasEulerCache) {
        return m_LocalEuler;
    }
    // 自实现 YXZ 分解（与 SetLocalEuler 的 q = Y(yaw) * X(pitch) * Z(roll) 严格互逆）。
    // 不用 glm::eulerAngles：它的 roll/pitch/yaw 公式采用不同轴向约定，多轴组合时
    // 与我们的构建顺序不互逆（探针实测 (0.3, 0.5, -0.7) 往返对不上）。
    // 旋转矩阵 R = Ry(yaw) * Rx(pitch) * Rz(roll)（数学行/列下标）：
    //   R[1][2] = -sin(pitch)
    //   R[1][0] = cos(pitch)·sin(roll)、R[1][1] = cos(pitch)·cos(roll)
    //   R[0][2] = sin(yaw)·cos(pitch)、R[2][2] = cos(yaw)·cos(pitch)
    // glm::mat3 是列主序，m[col][row]：R[1][2] 读 R[2][1]，以此类推。
    const glm::mat3 r = glm::mat3_cast(m_Rotation);
    const float sinPitch = std::clamp(-r[2][1], -1.0f, 1.0f);
    const float cosPitch = std::sqrt(std::max(0.0f, 1.0f - sinPitch * sinPitch));
    const float pitch = std::asin(sinPitch);
    float yaw = 0.0f;
    float roll = 0.0f;
    if (cosPitch > 1.0e-6f) {
        roll = std::atan2(r[0][1], r[1][1]);
        yaw = std::atan2(r[2][0], r[2][2]);
    } else {
        // 万向节死锁（pitch = ±90°）：yaw 与 roll 只有一个自由度，约定 roll = 0。
        roll = 0.0f;
        yaw = std::atan2(-r[0][2], r[0][0]);
    }
    // 回填缓存：四元数不变时反复读取结果一致（并在下次保存时稳定输出同一组欧拉角）。
    m_LocalEuler = glm::vec3{pitch, yaw, roll};
    m_HasEulerCache = true;
    return m_LocalEuler;
}

void Transform::SetLocalScale(glm::vec2 scale) {
    SetLocalScale(glm::vec3{scale.x, scale.y, 1.0f});
}

void Transform::SetLocalScale(glm::vec3 scale) {
    m_Scale = scale;
    MarkDirtyRecursive();
}

// ---- 层级 ----

void Transform::SetParent(Transform* newParent) {
    // 自己不能是自己的父；目标与现父相同（含都为 null）是无意义的重复操作。
    if (newParent == this || m_Parent == newParent) {
        return;
    }

    // 防环：沿 newParent 的祖先链找自己。找到 = 挂上去之后祖先链会指回
    // 自己，此后 EnsureWorld 的递归会无限循环。直接拒绝，不改任何状态。
    for (const Transform* p = newParent; p != nullptr; p = p->m_Parent) {
        if (p == this) {
            return;
        }
    }

    // 从旧父的 children 摘除（线性查找：子节点数量个位数，不必哈希）。
    if (m_Parent != nullptr) {
        auto& siblings = m_Parent->m_Children;
        const auto it = std::find(siblings.begin(), siblings.end(), this);
        if (it != siblings.end()) {
            siblings.erase(it);
        }
    }

    m_Parent = newParent;
    if (newParent != nullptr) {
        newParent->m_Children.push_back(this);
    }

    // local 不变、世界坐标随新父走——世界矩阵必须全部重算。
    MarkDirtyRecursive();
}

// ---- 世界结果 ----

const glm::mat4& Transform::WorldMatrix() {
    EnsureWorld();
    return m_World;
}

void Transform::UpdateWorldRecursive() {
    EnsureWorld();
    for (Transform* child : m_Children) {
        child->UpdateWorldRecursive();
    }
}

// ---- 私有 ----

void Transform::MarkDirtyRecursive() {
    m_Dirty = true;
    for (Transform* child : m_Children) {
        child->MarkDirtyRecursive();
    }
}

void Transform::EnsureWorld() {
    if (!m_Dirty) {
        return; // 缓存有效：这是"每帧只重算一次"的落点
    }

    // 惰性递归：父级的世界矩阵通过它自己的 WorldMatrix() 获得——
    // 父若也脏，会先重算自己（并继续向上递归）。
    // "父先于子更新"由这条调用链保证，不依赖遍历次序。
    const glm::mat4 parentWorld =
        (m_Parent != nullptr) ? m_Parent->WorldMatrix() : glm::mat4{1.0f};

    m_World = parentWorld * LocalMatrix();
    m_Dirty = false;
    ++m_RecomputeCount;
}

glm::mat4 Transform::LocalMatrix() const {
    // T * R * S：矩阵右乘先作用——先缩放、再旋转、最后平移。
    // 顺序错了（比如 S * R）旋转就会绕"被缩放过的原点"转，表现为椭圆轨迹。
    // 旋转矩阵由四元数经 glm::mat4_cast 展开（M8.3）：纯 z 旋转时与旧实现
    // glm::rotate(mat4, θ, +z) 同向且数值一致（见 M8.3 探针）。
    const glm::mat4 t = glm::translate(glm::mat4(1.0f), m_LocalPosition);
    const glm::mat4 r = glm::mat4_cast(m_Rotation);
    const glm::mat4 s = glm::scale(glm::mat4(1.0f), m_Scale);
    return t * r * s;
}

} // namespace gs

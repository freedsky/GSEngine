#include "framework/Transform.h"

#include <algorithm>

// glm::translate / rotate / scale 是 gtc 扩展函数，不在核心 glm.hpp 里——
// 忘了这一行的话会报"不是 glm 的成员"。
#include <glm/gtc/matrix_transform.hpp>

namespace eva {

// ---- 局部属性（修改即置脏整棵子树） ----

void Transform::SetLocalPosition(glm::vec2 position) {
    m_LocalPosition = position;
    MarkDirtyRecursive();
}

void Transform::SetLocalRotation(float radians) {
    m_Rotation = radians;
    MarkDirtyRecursive();
}

void Transform::SetLocalScale(glm::vec2 scale) {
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
    const glm::mat4 t =
        glm::translate(glm::mat4(1.0f), glm::vec3(m_LocalPosition, 0.0f));
    const glm::mat4 r =
        glm::rotate(glm::mat4(1.0f), m_Rotation, glm::vec3(0.0f, 0.0f, 1.0f));
    const glm::mat4 s = glm::scale(glm::mat4(1.0f), glm::vec3(m_Scale, 1.0f));
    return t * r * s;
}

} // namespace eva

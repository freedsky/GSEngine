#pragma once

// ---- 物理世界参数与单位标定 --------------------------------------------------
//
// 单位标定（§4.5）一处写死、只换算一次：
//   - 2D：引擎世界是像素（一个基准精灵 32px = 1m），像素 ↔ 米换算只在
//         physics/backend/box2d/（Box2DConv.h 及 Box2DWorld2D 内部换算）使用；
//         上层统一通过 PhysicsGravity2DFrom3D 等辅助函数转换重力；
//   - 3D：1 引擎单位 = 1 米，无缩放。
// 默认重力方向依据现有源码核实（不是猜）：
//   - 2D：Camera2D 世界坐标原点左上、Y 向下（Camera2D.cpp），因此重力取 +Y；
//   - 3D：引擎 3D 为 Y 向上（与 glm/Jolt 默认一致），重力取 -Y。

#include <glm/glm.hpp>

#include "core/Types.h"

namespace gs {

// 2D 像素 ↔ 米 标定常量。调手感只改这一个值（R3）。
inline constexpr float kPixelsPerMeter = 32.0f;

// 以 3D 标准重力（m/s²，Y 向上）为输入，换算为 2D 像素重力（px/s²，Y 向下）。
[[nodiscard]] inline glm::vec2 PhysicsGravity2DFrom3D(const glm::vec3& gravityMps2) noexcept {
    return glm::vec2{gravityMps2.x * kPixelsPerMeter, -gravityMps2.y * kPixelsPerMeter};
}

// 2D 物理任务系统注入点（M9.2 预留）：默认空回调 = Box2D 单线程执行。
// 签名与 Box2D v3 的 task/enqueue/finish 回调同构，宿主可接自己的线程池。
using PhysicsTaskCallback = void (*)(void* taskContext);
using PhysicsEnqueueTaskCallback = void* (*)(PhysicsTaskCallback task, void* taskContext,
                                             void* userContext);
using PhysicsFinishTaskCallback = void (*)(void* userTask, void* userContext);

struct PhysicsTaskSystem2D {
    PhysicsEnqueueTaskCallback enqueueTask = nullptr;
    PhysicsFinishTaskCallback finishTask = nullptr;
    void* userContext = nullptr;
    int workerCount = 1;
};

struct PhysicsSettings2D {
    // 引擎单位（像素/秒²）：9.8 m/s² × 32 px/m。方向 +Y（世界 Y 向下）。
    glm::vec2 gravity{0.0f, 9.8f * kPixelsPerMeter};

    float fixedDt = 1.0f / 60.0f;
    int maxSubSteps = 5;
    // Box2D v3 用 subStepCount 代替 v2 的 velocity/position iterations
    int subStepCount = 4;

    // 2D 材质默认值仅作数据默认；Box2D 形状材质直接取 Collider2D 上的显式值，
    // 密度为 0 时由 Box2D 按形状几何自动推导质量（既有玩法语义，不在此兜底覆盖）。
    float defaultDensity = 1.0f;
    float defaultFriction = 0.5f;
    float defaultRestitution = 0.0f;

    // M9.2 预留多线程注入点：未设置回调时 Box2D 单线程（workerCount=1）。
    PhysicsTaskSystem2D taskSystem;
};

struct PhysicsSettings3D {
    // 引擎单位（米/秒²），3D 世界 Y 向上。
    glm::vec3 gravity{0.0f, -9.8f, 0.0f};

    float fixedDt = 1.0f / 60.0f;
    int maxSubSteps = 5;

    // 世界容量（Jolt PhysicsSystem::Init 的硬上限）
    u32 maxBodies = 4096;
    u32 maxBodyPairs = 8192;
    u32 maxContactConstraints = 8192;

    float defaultDensity = 1.0f;
    float defaultFriction = 0.5f;
    float defaultRestitution = 0.0f;
};

} // namespace gs

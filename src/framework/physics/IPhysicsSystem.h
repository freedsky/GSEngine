#pragma once

// ---- IPhysicsSystem ---------------------------------------------------------
// Scene 的物理系统挂钩协议（§3.4）：Scene::Update 在组件 Update 之前依次调用
// PreStep → Step → PostStep；Scene 只持有非拥有指针，系统生命周期归宿主。
//
// 为什么放在 framework/physics 而不是 physics/：签名带 Scene&，物理核心层
// （src/physics/）承诺不依赖 framework，接口本身属于"场景挂钩"这一侧。

namespace gs {

class Scene;

class IPhysicsSystem {
public:
    virtual ~IPhysicsSystem() = default;

    // 实体 Transform → 物理体增量同步；同时在此发现新建/销毁的物理组件。
    virtual void PreStep(Scene& scene) = 0;

    // 固定步累加推进（内部 while(acc >= fixedDt && steps < maxSubSteps)）。
    virtual void Step(float deltaSeconds) = 0;

    // 物理体新位姿 → Transform 写回（标脏）。
    virtual void PostStep(Scene& scene) = 0;
};

} // namespace gs

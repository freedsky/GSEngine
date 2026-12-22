#pragma once

// ---- 物理世界统一创建入口（§3.1）---------------------------------------------
// 与 foundation/Renderer2DFactory.h 同一模式：上层只面向 IPhysicsWorld*D，
// 后端选择与头文件依赖收口在这里。
// 当前实现构造即创建世界，总是返回有效对象；保留 nullptr 检查约定给未来可失败的后端。

#include <memory>

#include "physics/CharacterBridge3D.h"
#include "physics/IPhysicsWorld2D.h"
#include "physics/IPhysicsWorld3D.h"
#include "physics/backend/box2d/Box2DWorld2D.h"
#include "physics/backend/jolt/JoltCharacterBridge.h"
#include "physics/backend/jolt/JoltWorld3D.h"

namespace gs {

[[nodiscard]] inline std::unique_ptr<IPhysicsWorld2D> CreatePhysicsWorld2D() {
    return std::make_unique<Box2DWorld2D>();
}

[[nodiscard]] inline std::unique_ptr<IPhysicsWorld2D> CreatePhysicsWorld2D(
    const PhysicsSettings2D& settings) {
    return std::make_unique<Box2DWorld2D>(settings);
}

[[nodiscard]] inline std::unique_ptr<IPhysicsWorld3D> CreatePhysicsWorld3D() {
    return std::make_unique<JoltWorld3D>();
}

[[nodiscard]] inline std::unique_ptr<IPhysicsWorld3D> CreatePhysicsWorld3D(
    const PhysicsSettings3D& settings) {
    return std::make_unique<JoltWorld3D>(settings);
}

// 3D 角色桥接（M9.6）：必须与 world 使用同一生命周期（world 先于 bridge 构造、后于 bridge 销毁）。
[[nodiscard]] inline std::unique_ptr<ICharacterBridge3D> CreatePhysicsCharacterBridge3D(
    IPhysicsWorld3D* world) {
    if (world == nullptr) {
        return nullptr;
    }
    // 工程以 /GR- 构建，不能使用 dynamic_cast。当前仅有 Jolt 3D 后端且 world 均由本工厂创建，
    // 此处 static_cast 安全；未来接入其他 3D 后端时需在此按后端类型分发。
    return static_cast<JoltWorld3D*>(world)->CreateCharacterBridge3D();
}

// 进程级物理后端全局引用（M9.7，Jolt Factory/类型注册等）：
// 宿主（如 SceneManager）在跨场景切换期间保活，避免最后一个世界销毁后立刻反初始化、
// 下一个场景又重建全局。引用计数配对调用；具体实现由后端提供。
void RetainPhysicsBackendGlobals();
void ReleasePhysicsBackendGlobals();

} // namespace gs

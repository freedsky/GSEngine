#include "game/JRPGRuntime.h"

#include "app/EngineContext.h"
#include "core/Color.h"
#include "core/GameContext.h"
#include "core/Log.h"
#include "render/Device.h"

namespace game {

JRPGRuntime::JRPGRuntime() = default;
JRPGRuntime::~JRPGRuntime() = default;

void JRPGRuntime::OnAttach(gs::EngineContext& ctx) {
    Layer::OnAttach(ctx);
    ctx.device.SetClearColor(gs::Color{0.06f, 0.07f, 0.10f, 1.0f});

    m_Context = std::make_unique<jrpg::GameContext>();
    m_Context->States().Push(jrpg::GameStateKind::Title);
    GS_LOG_INFO("JRPGRuntime: F0 骨架已挂载（EventBus/LogicClock/Rng/GameStateStack/SaveManager/TableLoader/Registry），"
                "初始状态={}",
                jrpg::GameStateKindName(jrpg::GameStateKind::Title));
}

void JRPGRuntime::OnDetach() {
    // 先释放框架上下文（system 逆序析构），再交还 Layer 基类。
    m_Context.reset();
    Layer::OnDetach();
}

void JRPGRuntime::OnFixedUpdate(float fixedDt) {
    if (m_Context == nullptr) {
        return;
    }
    const int steps = m_Context->Clock().Advance(fixedDt);
    // M0 暂无 F1 system；M1 起在这里按 steps 驱动 systems（每个逻辑步确定性执行）。
    (void)steps;
}

void JRPGRuntime::OnUpdate(float dt) {
    (void)dt;
}

void JRPGRuntime::OnRender() {
    if (m_Ctx == nullptr) {
        return;
    }
    m_Ctx->device.Clear(); // 清屏是"画这一帧"的第一件事，引擎不代劳
}

} // namespace game

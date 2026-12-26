#pragma once

// JRPGRuntime：框架与引擎的唯一接缝（F2 完整形态见设计 §三，本文件当前是 M0 最小壳）。
//
// 现在做三件事：
//   1. 随 Layer 生命周期创建/销毁 jrpg::GameContext（框架没有全局单例）；
//   2. 在 OnFixedUpdate 中把引擎固定步交给 LogicClock，换算成逻辑步；
//   3. OnRender 负责清屏（引擎不代清屏）。
// F1 systems / F2 BattleStage、FieldStage、RenderOrchestrator 等都从这里接入；
// main.cpp 只负责组装本 Layer（+ 调试控制台 overlay）。

#include <memory>

#include "app/Layer.h"

namespace jrpg {
class GameContext;
}

namespace game {

class JRPGRuntime final : public gs::Layer {
public:
    JRPGRuntime();
    ~JRPGRuntime() override;

    void OnAttach(gs::EngineContext& ctx) override;
    void OnDetach() override;
    void OnFixedUpdate(float fixedDt) override;
    void OnUpdate(float dt) override;
    void OnRender() override;

    [[nodiscard]] const char* GetName() const noexcept override { return "JRPGRuntime"; }

    // 仅在本 Layer 挂载期间有效；未挂载时返回 nullptr。
    [[nodiscard]] jrpg::GameContext* Context() noexcept { return m_Context.get(); }
    [[nodiscard]] const jrpg::GameContext* Context() const noexcept { return m_Context.get(); }

private:
    std::unique_ptr<jrpg::GameContext> m_Context;
};

} // namespace game

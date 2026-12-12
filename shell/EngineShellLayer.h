#pragma once

// 引擎宿主层（Shell）：把"引擎能开机"这件事变成看得见的一帧画面。
//
// ============================================================================
// 为什么引擎工程里要有一个"看起来什么都不做"的层
// ============================================================================
//
// 静态库按 F5 是跑不起来的（`.lib` 不是可执行文件）。想验一句"引擎装好了没"，
// 最省事的办法不是写一堆自检代码，而是给一个**最小可运行宿主**：
// 开窗 → 清屏 → 用引擎自己的字体画两行字 → 叠上调试 HUD。
//
// 它演示的正是引擎的四条主干：窗口（platform）、渲染器（render）、
// 字体排版（foundation）、资源缓存（assets）。四条里坏一条，这块屏幕上立刻少东西。
//
// 它不是 demo、也不是游戏：没有玩法、没有状态、没有存档。后续真正的游戏
// 会用自己的 Layer 替换它，届时这个文件可以整份删掉。

#include <memory>

#include "app/Layer.h"
#include "assets/FontData.h"
#include "foundation/DebugOverlay.h"
#include "foundation/TextRenderer.h"
#include "render/Camera2D.h"

namespace eva {
class IRenderer2D;
class Event;
} // namespace eva

namespace gs {

class EngineShellLayer final : public eva::Layer {
public:
    void OnAttach(eva::EngineContext& ctx) override;
    void OnDetach() override;
    void OnUpdate(float dt) override;
    void OnRender() override;
    bool OnEvent(eva::Event& event) override;

    // 必须报名字：Application 挂载时打的就是这一行。
    // 不覆盖的话日志里会是基类默认值「Layer attached: Layer」——
    // 两个无名层挂在一起，排查时根本分不清是谁。
    [[nodiscard]] const char* GetName() const noexcept override { return "EngineShellLayer"; }

private:
    // 本层自己的渲染器。引擎不提供"全局 renderer"：谁画谁有，
    // 统计（draw call / quad）才归属清楚。
    std::unique_ptr<eva::IRenderer2D> m_Renderer2D;

    // 字体是纯数据，纹理由 EngineContext::resources 持有——这里只借用。
    eva::FontData m_Font;
    eva::TextRenderer m_Text;
    eva::Camera2D m_Camera;

    eva::DebugOverlay m_Overlay;

    float m_Time = 0.0f;
    bool m_Ready = false;
};

} // namespace gs

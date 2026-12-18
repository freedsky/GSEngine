#pragma once

#include <memory>

#include "app/Layer.h"
#include "assets/FontData.h"
#include "foundation/TextRenderer.h"
#include "render/Camera2D.h"
#include "render/Camera3D.h"

namespace gs {

class IRenderer2D;
class IRenderer3D;
class ITexture;
class Mesh;

// 3D 示例层：独立的 Layer，不改动 EngineShellLayer 的 2D 基线画面。
//   - 3D：程序化立方体/地面 + 棋盘格贴图 + Lambert 光照 + 深度遮挡；
//   - 2D：同帧在 3D 之上叠加文字与半透明 HUD 底板（证明两套渲染器互不干扰）；
//   - 需要的渲染目标：带深度的离屏 FBO（AppConfig: virtualWidth/Height > 0 且 depthBuffer=true）。
// 由宿主 --scene=3d 选中。
class Scene3DLayer final : public Layer {
public:
    Scene3DLayer();
    ~Scene3DLayer() override;

    void OnAttach(EngineContext& ctx) override;
    void OnDetach() override;
    void OnUpdate(float dt) override;
    void OnRender() override;

    [[nodiscard]] const char* GetName() const noexcept override { return "Scene3D"; }

private:
    std::unique_ptr<IRenderer3D> m_Renderer3D;
    std::unique_ptr<IRenderer2D> m_Renderer2D;

    std::shared_ptr<Mesh> m_BoxMesh;
    std::shared_ptr<Mesh> m_GroundMesh;
    std::shared_ptr<ITexture> m_CheckerTexture;

    FontData m_Font;
    TextRenderer m_Text;
    Camera3D m_Camera3D;
    Camera2D m_Camera2D;

    float m_Time = 0.0f;
    // 3D 阶段是否可用（渲染器与网格都就绪）。2D HUD 只看 m_Renderer2D，不受它影响：
    // 3D 初始化失败时仍能在清屏色上显示 HUD 文字与统计（0 次绘制）。
    bool m_Scene3DReady = false;
    bool m_LoggedMissingDepth = false;
};

} // namespace gs

#pragma once

#include <memory>

#include "app/Layer.h"
#include "core/Types.h"
#include "render/Camera2D.h"

namespace gs {

class Entity;
class IRenderer2D;
class SceneManager;

// 模板自带的第一个 Layer：开窗 → 一个 SpriteRenderer 实体在场景里左右巡游 → 打一条启动日志。
// 冒烟通过后就从这里开始写玩法（或拆成多个 Layer）。
class GameLayer final : public Layer {
public:
    GameLayer();
    ~GameLayer() override;

    void OnAttach(EngineContext& ctx) override;
    void OnDetach() override;
    void OnUpdate(float dt) override;
    void OnRender() override;

    [[nodiscard]] const char* GetName() const noexcept override { return "GameLayer"; }

private:
    std::unique_ptr<IRenderer2D> m_Renderer;
    std::unique_ptr<SceneManager> m_Scenes;
    Camera2D m_Camera;
    Entity* m_Player = nullptr;
    glm::vec2 m_Home{640.0f, 380.0f};
    float m_Elapsed = 0.0f;
};

} // namespace gs

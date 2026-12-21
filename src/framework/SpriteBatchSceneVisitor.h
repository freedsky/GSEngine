#pragma once

// 2D 场景渲染访问器（M8.2）：把 Scene::CollectDrawables 的收集结果直接转发给 IRenderer2D。
//
// 迁移 Scene::Render(IRenderer2D&) 的调用点（SceneManager 的多场景渲染栈）时使用：
// 场景栈语义（blocksUpdate / blocksRender / 淡出淡入）属于宿主编排，不进入 framework。
// VisitMesh 目前为空操作——SceneManager 是 2D 场景栈宿主，3D 场景渲染由编辑器/游戏宿主
// 按同一协议自行分遍（见 docs/场景整合方案计划书.md §2.2/§2.3）。

#include "framework/SceneDrawVisitor.h"
#include "render/Renderer2D.h"
#include "render/Sprite.h"

namespace gs {

class SpriteBatchSceneVisitor final : public ISceneDrawVisitor {
public:
    explicit SpriteBatchSceneVisitor(IRenderer2D& renderer) noexcept : m_Renderer(renderer) {}

    void VisitSprite(const Sprite& sprite) override { m_Renderer.DrawSprite(sprite); }
    void VisitMesh(const MeshDrawItem& item) override { (void)item; }

private:
    IRenderer2D& m_Renderer;
};

} // namespace gs

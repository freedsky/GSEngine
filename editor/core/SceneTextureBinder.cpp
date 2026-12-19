#include "editor/core/SceneTextureBinder.h"

#include "core/Log.h"
#include "foundation/ResourceManager.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/Scene.h"
#include "render/Texture.h"

namespace gs::editor {

void SceneTextureBinder::BindEntity(gs::Entity& entity, gs::ResourceManager& resources) {
    auto* renderer = entity.Get<gs::SpriteRenderer>();
    if (renderer == nullptr) {
        return;
    }
    if (renderer->texturePath.empty()) {
        renderer->texture = nullptr; // 无纹理：渲染层按纯色块处理
        return;
    }

    const gs::ITexture* texture = resources.LoadTexture(renderer->texturePath);
    if (texture == nullptr) {
        // LoadTexture 内部已记录具体失败原因（读文件/解码/上传），这里补业务上下文。
        GS_LOG_WARN("纹理回填失败: 实体 '{}' 的 texturePath '{}' 无法加载，将按纯色块显示",
                    entity.name, renderer->texturePath);
    }
    renderer->texture = texture;
}

void SceneTextureBinder::Bind(gs::Scene& scene, gs::ResourceManager& resources) {
    scene.ForEachEntity(
        [&resources](gs::Entity& entity) { SceneTextureBinder::BindEntity(entity, resources); });
}

} // namespace gs::editor

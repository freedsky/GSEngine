#include "editor/core/SceneTextureBinder.h"

#include "assets/FontData.h"
#include "core/Log.h"
#include "foundation/PrimitiveMeshCache.h"
#include "foundation/ResourceManager.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/MeshRenderer.h"
#include "framework/Scene.h"
#include "framework/gui/UIImage.h"
#include "framework/gui/UIRoot.h"
#include "framework/gui/UIText.h"

namespace gs::editor {

bool SceneTextureBinder::NeedsRebind(std::string_view typeName) noexcept {
    return typeName == "SpriteRenderer" || typeName == "MeshRenderer" || typeName == "UIImage" ||
           typeName == "UIText" || typeName == "UIRoot";
}

void SceneTextureBinder::BindEntity(gs::Entity& entity, gs::ResourceManager& resources) {
    if (auto* renderer = entity.Get<gs::SpriteRenderer>()) {
        if (renderer->texturePath.empty()) {
            renderer->texture = nullptr; // 无纹理：渲染层按纯色块处理
        } else {
            const gs::ITexture* texture = resources.LoadTexture(renderer->texturePath);
            if (texture == nullptr) {
                // LoadTexture 内部已记录具体失败原因（读文件/解码/上传），这里补业务上下文。
                GS_LOG_WARN("纹理回填失败: 实体 '{}' 的 texturePath '{}' 无法加载，将按纯色块显示",
                            entity.name, renderer->texturePath);
            }
            renderer->texture = texture;
        }
    }

    // 3D 网格（M8.2）：网格指针由进程级缓存回填，纹理与 SpriteRenderer 同路径同规则。
    if (auto* mesh = entity.Get<gs::MeshRenderer>()) {
        mesh->mesh = (mesh->primitive == gs::MeshRenderer::Primitive::Plane)
                         ? gs::PrimitiveMeshCache::Plane()
                         : gs::PrimitiveMeshCache::Box();
        if (mesh->texturePath.empty()) {
            mesh->texture = nullptr; // 无纹理：渲染层用 1×1 白纹理 × color
        } else {
            const gs::ITexture* texture = resources.LoadTexture(mesh->texturePath);
            if (texture == nullptr) {
                GS_LOG_WARN("3D 纹理回填失败: 实体 '{}' 的 texturePath '{}' 无法加载，将按纯色显示",
                            entity.name, mesh->texturePath);
            }
            mesh->texture = texture;
        }
    }

    if (auto* image = entity.Get<gs::gui::UIImage>()) {
        if (image->texturePath.empty()) {
            image->texture = nullptr; // 无纹理：回退纯色块
        } else {
            const gs::ITexture* texture = resources.LoadTexture(image->texturePath);
            if (texture == nullptr) {
                GS_LOG_WARN("UI 纹理回填失败: 实体 '{}' 的 texturePath '{}' 无法加载，将按纯色块显示",
                            entity.name, image->texturePath);
            }
            image->texture = texture;
        }
    }

    if (auto* root = entity.Get<gs::gui::UIRoot>()) {
        if (root->defaultTexturePath.empty()) {
            root->defaultTexture = nullptr;
        } else {
            const gs::ITexture* texture = resources.LoadTexture(root->defaultTexturePath);
            if (texture == nullptr) {
                GS_LOG_WARN("UI 默认主题纹理回填失败: 实体 '{}' 的 defaultTexture '{}' 无法加载，将回退纯色块",
                            entity.name, root->defaultTexturePath);
            }
            root->defaultTexture = texture;
        }
    }

    if (auto* text = entity.Get<gs::gui::UIText>()) {
        if (text->fontPath.empty()) {
            text->font = nullptr;
            text->fontTexture = nullptr;
        } else {
            const gs::FontData* font = resources.LoadFont(text->fontPath);
            const gs::ITexture* atlas = nullptr;
            if (font != nullptr && !font->PagePath().empty()) {
                atlas = resources.LoadFontAtlas(*font);
            }
            if (font == nullptr || atlas == nullptr) {
                GS_LOG_WARN("UI 字体回填失败: 实体 '{}' 的 fontPath '{}' 无法加载，将不显示文字",
                            entity.name, text->fontPath);
                text->font = nullptr;
                text->fontTexture = nullptr;
            } else {
                text->font = font;
                text->fontTexture = atlas;
            }
        }
    }
}

void SceneTextureBinder::Bind(gs::Scene& scene, gs::ResourceManager& resources) {
    scene.ForEachEntity(
        [&resources](gs::Entity& entity) { SceneTextureBinder::BindEntity(entity, resources); });
}

} // namespace gs::editor

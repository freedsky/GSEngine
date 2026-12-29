#include "editor/core/SceneTextureBinder.h"

#include "assets/FontData.h"
#include "core/Log.h"
#include "foundation/ModelCache.h"
#include "foundation/PrimitiveMeshCache.h"
#include "foundation/ResourceManager.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/MeshRenderer.h"
#include "framework/Scene.h"
#include "framework/gui/UIImage.h"
#include "framework/gui/UIInteractive.h"
#include "framework/gui/UIRoot.h"
#include "framework/gui/UIText.h"

namespace gs::editor {

bool SceneTextureBinder::NeedsRebind(std::string_view typeName) noexcept {
    return typeName == "SpriteRenderer" || typeName == "MeshRenderer" || typeName == "UIImage" ||
           typeName == "UIText" || typeName == "UIRoot" || typeName == "UIButton" ||
           typeName == "UIToggle" || typeName == "UISlider";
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
        if (mesh->ownedMesh != nullptr) {
            // M16.3 流送地形 patch 等宿主自建网格：保持 ownedMesh，不用图元缓存覆盖。
            mesh->model = nullptr;
            mesh->mesh = mesh->ownedMesh.get();
        } else if (!mesh->modelPath.empty()) {
            // 模型实体（M10）：解析/取缓存 → 回填借用指针；失败时 model=nullptr（Scene 跳过绘制）。
            mesh->model = gs::ModelCache::Load(mesh->modelPath, resources);
            mesh->mesh = nullptr;
            if (mesh->model == nullptr) {
                GS_LOG_WARN("模型回填失败: 实体 '{}' 的 modelPath '{}' 无法加载，该实体不渲染",
                            entity.name, mesh->modelPath);
            }
        } else {
            mesh->model = nullptr;
            switch (mesh->primitive) {
                case gs::MeshRenderer::Primitive::Plane:
                    mesh->mesh = gs::PrimitiveMeshCache::Plane();
                    break;
                case gs::MeshRenderer::Primitive::Terrain:
                    mesh->mesh = gs::PrimitiveMeshCache::Terrain();
                    break;
                case gs::MeshRenderer::Primitive::Box:
                default:
                    mesh->mesh = gs::PrimitiveMeshCache::Box();
                    break;
            }
        }
        if (mesh->texturePath.empty()) {
            mesh->texture = nullptr; // 无纹理：渲染层用 1×1 白纹理 × color（模型则由材质贴图决定）
        } else {
            const gs::ITexture* texture = mesh->layered
                                              ? resources.LoadTiledTexture(mesh->texturePath)
                                              : resources.LoadTexture(mesh->texturePath);
            if (texture == nullptr) {
                GS_LOG_WARN("3D 纹理回填失败: 实体 '{}' 的 texturePath '{}' 无法加载，将按纯色显示",
                            entity.name, mesh->texturePath);
            }
            mesh->texture = texture;
        }
        if (mesh->layered) {
            for (std::size_t i = 0; i < mesh->layerTexturePaths.size(); ++i) {
                const std::string& path = mesh->layerTexturePaths[i];
                if (path.empty()) {
                    mesh->layerTextures[i] = nullptr;
                    continue;
                }
                const gs::ITexture* layerTexture = resources.LoadTiledTexture(path);
                if (layerTexture == nullptr) {
                    GS_LOG_WARN("3D 层纹理回填失败: 实体 '{}' 的第 {} 层 '{}' 无法加载，将用白色回退",
                                entity.name, i + 2, path);
                }
                mesh->layerTextures[i] = layerTexture;
            }
        } else {
            mesh->layerTextures = {nullptr, nullptr, nullptr};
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

    // P2-E1：交互组件 SpriteSwap 的每态贴图回填（非拥有指针）。
    if (auto* inter = entity.Get<gs::gui::UIInteractive>()) {
        const auto loadSprite = [&resources](const std::string& path) -> const gs::ITexture* {
            if (path.empty()) {
                return nullptr;
            }
            return resources.LoadTexture(path);
        };
        inter->normalTexture = loadSprite(inter->normalSprite);
        inter->highlightedTexture = loadSprite(inter->highlightedSprite);
        inter->pressedTexture = loadSprite(inter->pressedSprite);
        inter->disabledTexture = loadSprite(inter->disabledSprite);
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

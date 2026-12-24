#include "framework/ResourceBinder.h"

#include "assets/AssetManifest.h"
#include "assets/AssetRef.h"
#include "core/Log.h"
#include "foundation/ModelCache.h"
#include "foundation/ResourceManager.h"
#include "framework/Components.h"
#include "framework/MeshRenderer.h"
#include "framework/Scene.h"
#include "framework/gui/UIImage.h"
#include "framework/gui/UIText.h"
#include "render/Texture.h"

namespace gs {
namespace {

// 优先按 guid 经 manifest 解析路径；否则回退组件自带路径。
std::string ResolvePath(const AssetManifest* manifest, const AssetRef& ref,
                        const std::string& fallback) {
    if (manifest != nullptr && !ref.id.empty()) {
        const std::string resolved = manifest->PathOf(ref.id);
        if (!resolved.empty()) {
            return resolved;
        }
    }
    return fallback;
}

} // namespace

std::string LoadReport::ToString() const {
    std::string out;
    out += "LoadReport: ";
    out += std::to_string(issues.size());
    out += " issue(s)\n";
    for (const BindingIssue& issue : issues) {
        out += "  - [" + issue.component + "." + issue.field + "] entity='" + issue.entityName +
               "' path='" + issue.path + "': " + issue.reason + "\n";
    }
    return out;
}

LoadReport BindSceneResources(Scene& scene, ResourceManager& resources,
                              const AssetManifest* manifest) {
    LoadReport report;

    // 2D 精灵：texturePath(或 guid) -> texture
    scene.ForEach<SpriteRenderer>([&](Entity& entity, SpriteRenderer& sprite) {
        if (sprite.texture != nullptr) {
            return;
        }
        const std::string path = ResolvePath(manifest, sprite.textureRef, sprite.texturePath);
        if (path.empty()) {
            return;
        }
        const ITexture* texture = resources.LoadTexture(path);
        if (texture == nullptr) {
            sprite.texture = resources.GetMissingTexturePlaceholder();
            report.issues.push_back(BindingIssue{entity.id, entity.name, "SpriteRenderer",
                                                 "texture", path, "纹理加载失败，已用占位"});
        } else {
            sprite.texture = texture;
        }
    });

    // 3D 网格：modelPath(或 guid) -> model；texturePath(或 guid) -> texture
    scene.ForEach<MeshRenderer>([&](Entity& entity, MeshRenderer& mesh) {
        if (!mesh.modelPath.empty() || !mesh.modelRef.id.empty()) {
            if (mesh.model == nullptr) {
                const std::string modelPath = ResolvePath(manifest, mesh.modelRef, mesh.modelPath);
                if (!modelPath.empty()) {
                    const Model* model = ModelCache::Load(modelPath, resources);
                    if (model == nullptr) {
                        report.issues.push_back(BindingIssue{entity.id, entity.name, "MeshRenderer",
                                                             "model", modelPath, "模型加载失败"});
                    } else {
                        mesh.model = model;
                    }
                }
            }
        }
        if (mesh.texture == nullptr) {
            const std::string path = ResolvePath(manifest, mesh.textureRef, mesh.texturePath);
            if (!path.empty()) {
                const ITexture* texture = resources.LoadTexture(path);
                if (texture == nullptr) {
                    mesh.texture = resources.GetMissingTexturePlaceholder();
                    report.issues.push_back(BindingIssue{entity.id, entity.name, "MeshRenderer",
                                                         "texture", path, "纹理加载失败，已用占位"});
                } else {
                    mesh.texture = texture;
                }
            }
        }
    });

    // GUI：UIImage -> texture；UIText -> font（未回填时按路径/guid 加载）
    scene.ForEach<gui::UIImage>([&](Entity& entity, gui::UIImage& image) {
        if (image.texture != nullptr) {
            return;
        }
        const std::string path = ResolvePath(manifest, image.textureRef, image.texturePath);
        if (path.empty()) {
            return;
        }
        const ITexture* texture = resources.LoadTexture(path);
        if (texture == nullptr) {
            image.texture = resources.GetMissingTexturePlaceholder();
            report.issues.push_back(
                BindingIssue{entity.id, entity.name, "UIImage", "texture", path, "纹理加载失败，已用占位"});
        } else {
            image.texture = texture;
        }
    });
    scene.ForEach<gui::UIText>([&](Entity& entity, gui::UIText& text) {
        if (text.font != nullptr) {
            return;
        }
        const std::string path = ResolvePath(manifest, text.fontRef, text.fontPath);
        if (path.empty()) {
            return;
        }
        const FontData* font = resources.LoadFont(path);
        if (font == nullptr) {
            report.issues.push_back(
                BindingIssue{entity.id, entity.name, "UIText", "font", path, "字体加载失败"});
        } else {
            text.font = font;
        }
    });

    if (!report.Ok()) {
        GS_LOG_ERROR("ResourceBinder: {} 个资源引用缺失/失败\n{}", report.IssueCount(),
                     report.ToString());
    } else {
        GS_LOG_INFO("ResourceBinder: 全部资源引用已回填（0 缺失）");
    }
    return report;
}

void PopulateAssetRefs(Scene& scene, AssetManifest& manifest) {
    scene.ForEach<SpriteRenderer>([&](Entity&, SpriteRenderer& sprite) {
        if (!sprite.texturePath.empty()) {
            sprite.textureRef.id = manifest.EnsureId(sprite.texturePath);
        }
    });
    scene.ForEach<MeshRenderer>([&](Entity&, MeshRenderer& mesh) {
        if (!mesh.texturePath.empty()) {
            mesh.textureRef.id = manifest.EnsureId(mesh.texturePath);
        }
        if (!mesh.modelPath.empty()) {
            mesh.modelRef.id = manifest.EnsureId(mesh.modelPath);
        }
    });
    scene.ForEach<gui::UIImage>([&](Entity&, gui::UIImage& image) {
        if (!image.texturePath.empty()) {
            image.textureRef.id = manifest.EnsureId(image.texturePath);
        }
    });
    scene.ForEach<gui::UIText>([&](Entity&, gui::UIText& text) {
        if (!text.fontPath.empty()) {
            text.fontRef.id = manifest.EnsureId(text.fontPath);
        }
    });
}

} // namespace gs

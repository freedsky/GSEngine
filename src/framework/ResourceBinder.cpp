#include "framework/ResourceBinder.h"

#include "core/Log.h"
#include "foundation/ModelCache.h"
#include "foundation/ResourceManager.h"
#include "framework/Components.h"
#include "framework/MeshRenderer.h"
#include "framework/Scene.h"
#include "render/Texture.h"

namespace gs {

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

LoadReport BindSceneResources(Scene& scene, ResourceManager& resources) {
    LoadReport report;

    // 2D 精灵：texturePath -> texture
    scene.ForEach<SpriteRenderer>([&](Entity& entity, SpriteRenderer& sprite) {
        if (sprite.texture != nullptr || sprite.texturePath.empty()) {
            return;
        }
        const ITexture* texture = resources.LoadTexture(sprite.texturePath);
        if (texture == nullptr) {
            sprite.texture = resources.GetMissingTexturePlaceholder();
            report.issues.push_back(BindingIssue{entity.id, entity.name, "SpriteRenderer",
                                                 "texture", sprite.texturePath,
                                                 "纹理加载失败，已用占位"});
        } else {
            sprite.texture = texture;
        }
    });

    // 3D 网格：modelPath -> model；texturePath -> texture
    scene.ForEach<MeshRenderer>([&](Entity& entity, MeshRenderer& mesh) {
        if (!mesh.modelPath.empty() && mesh.model == nullptr) {
            const Model* model = ModelCache::Load(mesh.modelPath, resources);
            if (model == nullptr) {
                report.issues.push_back(BindingIssue{entity.id, entity.name, "MeshRenderer", "model",
                                                     mesh.modelPath, "模型加载失败"});
            } else {
                mesh.model = model;
            }
        }
        if (mesh.texture == nullptr && !mesh.texturePath.empty()) {
            const ITexture* texture = resources.LoadTexture(mesh.texturePath);
            if (texture == nullptr) {
                mesh.texture = resources.GetMissingTexturePlaceholder();
                report.issues.push_back(BindingIssue{entity.id, entity.name, "MeshRenderer",
                                                     "texture", mesh.texturePath,
                                                     "纹理加载失败，已用占位"});
            } else {
                mesh.texture = texture;
            }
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

} // namespace gs

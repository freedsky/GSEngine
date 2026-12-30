#include "framework/Scene.h"

#include <algorithm>
#include <utility>

#include "core/Log.h"
#include "framework/AmbientLight.h"
#include "framework/Components.h"
#include "framework/Light.h"
#include "framework/MeshRenderer.h"
#include "foundation/Lighting/LightCollector.h"
#include "render/Mesh.h"
#include "render/Model.h"
#include "framework/SceneDrawVisitor.h"
#include "framework/gui/UILayout.h"
#include "framework/physics/IPhysicsSystem.h"
#include "scripting/ScriptSystem.h"
#include "render/Sprite.h"
#include "render/Texture.h"

namespace gs {
namespace {

// UI 语义 vs 世界语义互斥（M8.4 §8.4.1）：带 UILayout 的实体同时挂世界渲染组件属于误配置
// （会同时被 UI 段与世界段各画一份），只告警一次——CollectDrawables 每帧都会调用，不设标志会刷屏。
bool g_WarnedUILayoutWorldRenderer = false;

// M15.4：MeshRenderer 的材质字段 → 绘制请求的 MaterialDesc（不透明默认 → 遮罩 / 半透明）。
MaterialDesc MakeDrawMaterial(const MeshRenderer& mesh) {
    MaterialDesc material;
    material.alphaTest = mesh.alphaTest;
    material.alphaCutoff = mesh.alphaCutoff;
    if (mesh.translucent) {
        material.state.blend = BlendMode::AlphaBlend;
    }
    material.layered = mesh.layered;
    material.layerTextures = mesh.layerTextures;
    material.layerUvScale = mesh.layerUvScale;
    return material;
}

} // namespace

// ---- 实体 ----

Entity& Scene::CreateEntity(std::string entityName, std::string entityTag) {
    // 先构造成 unique_ptr 再进容器：Entity 禁止移动，容器里放指针。
    auto entity = std::make_unique<Entity>(std::move(entityName));
    entity->tag = std::move(entityTag);

    const EntityId id = m_Entities.Create(std::move(entity));
    Entity* created = m_Entities.Get(id)->get();
    created->id = id;
    // 创建序：给"顺序"一个不依赖槽位复用的稳定来源（重载后 id.index 会逆序）。
    created->order = m_NextOrder++;
    created->uid = m_NextUid++;
    return *created;
}

void Scene::DestroyEntity(EntityId id) {
    // 只入队。真正的删除在 FlushDestroyQueue 里做——遍历中途删实体会崩。
    // 重复入队无害：Flush 时第二次查不到就已经跳过了。
    if (m_Entities.Valid(id)) {
        m_PendingDestroy.push_back(id);
    }
}

Entity* Scene::Find(EntityId id) {
    std::unique_ptr<Entity>* slot = m_Entities.Get(id);
    return (slot != nullptr) ? slot->get() : nullptr;
}

const Entity* Scene::Find(EntityId id) const {
    const std::unique_ptr<Entity>* slot = m_Entities.Get(id);
    return (slot != nullptr) ? slot->get() : nullptr;
}

Entity* Scene::FindByName(std::string_view entityName) {
    Entity* found = nullptr;
    m_Entities.ForEach([&found, entityName](std::unique_ptr<Entity>& entity) {
        if (found == nullptr && entity->name == entityName) {
            found = entity.get();
        }
    });
    return found;
}

Entity* Scene::FindByUid(u64 uid) {
    if (uid == 0) {
        return nullptr;
    }
    Entity* found = nullptr;
    m_Entities.ForEach([&found, uid](std::unique_ptr<Entity>& entity) {
        if (found == nullptr && entity->uid == uid) {
            found = entity.get();
        }
    });
    return found;
}

const Entity* Scene::FindByUid(u64 uid) const {
    return const_cast<Scene*>(this)->FindByUid(uid);
}

// ---- 驱动 ----

void Scene::Update(float deltaSeconds) {
    // 1) 世界矩阵：只从**根**出发（IsRoot 是 O(1)），递归覆盖整棵树。
    //    不按实体数组顺序直接算 world = parent.world * local——父可能排在子后面，
    //    子会用上一帧的父矩阵，表现为"子物体随机漂移，时好时坏"。
    //    这里不判 active：矩阵刷新很便宜（脏才重算），禁用实体的子节点仍要正确显示。
    RefreshTransforms();

    // 1.5) 物理三拍：实体 Transform → 物理 → 物理写回（在组件 Update 之前，§3.4）。
    for (IPhysicsSystem* system : m_PhysicsSystems) {
        if (system != nullptr) {
            system->PreStep(*this);
        }
    }
    for (IPhysicsSystem* system : m_PhysicsSystems) {
        if (system != nullptr) {
            system->Step(deltaSeconds);
        }
    }
    for (IPhysicsSystem* system : m_PhysicsSystems) {
        if (system != nullptr) {
            system->PostStep(*this);
        }
    }

    // 2) 组件更新（Entity::Update 内部会跳过 active=false 的实体）。
    m_Entities.ForEach([deltaSeconds](std::unique_ptr<Entity>& entity) {
        entity->Update(deltaSeconds);
    });

    // 2.5) 脚本相位（ScriptSystem 钩子）：LateUpdate 批 + 安全点结算。
    //      宿主未接线时内部直接返回（零开销零行为差）；放在销毁兑现之前，
    //      让脚本在安全点请求的销毁能在本帧统一兑现。
    ScriptSystem::Instance().OnSceneUpdate(*this, deltaSeconds);

    // 3) 本帧的销毁请求统一兑现。
    FlushDestroyQueue();
}

void Scene::RefreshTransforms() {
    m_Entities.ForEach([](std::unique_ptr<Entity>& entity) {
        if (entity->transform.IsRoot()) {
            entity->transform.UpdateWorldRecursive();
        }
    });
}

void Scene::FlushPendingDestroy() {
    FlushDestroyQueue();
}

void Scene::AddPhysicsSystem(IPhysicsSystem* system) {
    if (system == nullptr) {
        return;
    }
    if (std::find(m_PhysicsSystems.begin(), m_PhysicsSystems.end(), system) ==
        m_PhysicsSystems.end()) {
        m_PhysicsSystems.push_back(system);
    }
}

void Scene::RemovePhysicsSystem(IPhysicsSystem* system) {
    if (system == nullptr) {
        return;
    }
    m_PhysicsSystems.erase(
        std::remove(m_PhysicsSystems.begin(), m_PhysicsSystems.end(), system),
        m_PhysicsSystems.end());
}

void Scene::QueuePhysicsEvent(std::unique_ptr<Event> event) {
    if (event == nullptr) {
        return;
    }
    m_PendingPhysicsEvents.push_back(std::move(event));
}

std::vector<std::unique_ptr<Event>> Scene::DrainPhysicsEvents() {
    std::vector<std::unique_ptr<Event>> drained;
    drained.swap(m_PendingPhysicsEvents);
    return drained;
}

void Scene::CollectDrawables(ISceneDrawVisitor& visitor) {
    // 排序/分遍交给宿主（精灵批处理的 layer|order|texture|y 排序键在渲染层，
    // 3D/2D 分遍与绘制顺序属于宿主策略）。这里只按组件类型组装数据。
    // 这里不做 active 过滤：编辑器要能看见被禁用的对象，可见性属于上层策略。
    m_Entities.ForEach([&visitor](std::unique_ptr<Entity>& entity) {
        // UI 域实体（带 UILayout）只走屏幕空间 UI 段（gui::RenderUI），不进入世界收集：
        // UI 语义只认 UILayout 矩形，Transform/世界坐标对它无意义。误挂世界渲染组件时
        // 跳过并告警一次（M8.4 §8.4.1），避免同一实体被 UI 段与世界段各画一份。
        if (entity->Has<gui::UILayout>()) {
            if (entity->Get<SpriteRenderer>() != nullptr || entity->Get<MeshRenderer>() != nullptr) {
                if (!g_WarnedUILayoutWorldRenderer) {
                    g_WarnedUILayoutWorldRenderer = true;
                    GS_LOG_WARN("场景: 实体 '{}' 带 UILayout 又挂世界渲染组件，已按 UI 域跳过世界绘制"
                                "（UI 语义与世界语义互斥，只告警一次）",
                                entity->name);
                }
            }
            return;
        }
        if (entity->Get<SpriteRenderer>() != nullptr) {
            visitor.VisitSprite(MakeSprite(*entity));
        }
        if (const MeshRenderer* mesh = entity->Get<MeshRenderer>(); mesh != nullptr) {
            const u32 order = static_cast<u32>(std::min<u64>(entity->order, 0xFFFFFFFFull));
            const glm::mat4 baseModel = mesh->ModelMatrix(entity->transform.WorldMatrix());
            if (!mesh->modelPath.empty()) {
                // 模型实体（M10）：未回填/加载失败时跳过（不回退成图元，避免"加载失败却画出方块"）。
                if (mesh->model == nullptr) {
                    return;
                }
                const auto& materials = mesh->model->Materials();
                for (const ModelPart& part : mesh->model->Parts()) {
                    if (part.mesh == nullptr || !part.mesh->IsValid()) {
                        continue;
                    }
                    const ModelMaterialSlot* material =
                        part.materialIndex < materials.size() ? &materials[part.materialIndex]
                                                              : nullptr;
                    MeshDrawItem item;
                    item.mesh = part.mesh.get();
                    item.model = baseModel * part.localTransform;
                    // 材质贴图优先；缺贴图回退到组件 texturePath（统一走 MeshRenderer 的 UI）。
                    const ITexture* materialTexture =
                        material != nullptr ? material->texture : nullptr;
                    item.texture = materialTexture != nullptr ? materialTexture : mesh->texture;
                    item.tint = mesh->color * (material != nullptr ? material->tint
                                                                    : glm::vec4{1.0f});
                    item.order = order;
                    item.receiveLight = mesh->receiveLight;
                    item.material = MakeDrawMaterial(*mesh);
                    visitor.VisitMesh(item);
                }
                return;
            }
            MeshDrawItem item;
            item.mesh = mesh->mesh;
            item.model = baseModel;
            item.texture = mesh->texture;
            item.tint = mesh->color;
            item.order = order;
            item.receiveLight = mesh->receiveLight;
            item.material = MakeDrawMaterial(*mesh);
            visitor.VisitMesh(item);
        }
    });
}

void Scene::CollectLights(LightCollector& out) const {
    out.Clear();
    bool warnedMultipleAmbient = false;
    const AmbientLight* bestAmbient = nullptr;
    u32 bestAmbientOrder = 0xFFFFFFFFu;
    const_cast<Scene*>(this)->m_Entities.ForEach([&](std::unique_ptr<Entity>& entityPtr) {
        Entity& entity = *entityPtr;
        if (const Light* light = entity.Get<Light>(); light != nullptr) {
            // 世界矩阵列 2 = 本地 +Z（指向光源方向）；与 Camera 的"本地 -Z 为朝向"对称，
            // 即光源沿本地 -Z 照射。
            const glm::mat4& world = entity.transform.WorldMatrix();
            const glm::vec3 upAxis{world[2].x, world[2].y, world[2].z};
            const float axisLength = glm::length(upAxis);
            const glm::vec3 toLight = axisLength > 1e-6f ? upAxis / axisLength
                                                         : glm::vec3{0.0f, 1.0f, 0.0f};
            LightSample sample;
            sample.type = static_cast<LightType>(static_cast<int>(light->type));
            sample.position = glm::vec3{world[3].x, world[3].y, world[3].z};
            sample.toLightDirection = toLight;
            sample.color = light->color;
            sample.intensity = light->intensity;
            sample.range = light->range;
            // 半角 → 余弦：内锥角 <= 外锥角 ⇒ cosInner >= cosOuter。
            sample.cosInner = std::cos(glm::radians(std::clamp(light->spotInner, 0.0f, 89.0f)));
            sample.cosOuter = std::cos(glm::radians(std::clamp(light->spotOuter, 0.0f, 89.0f)));
            sample.castShadow = light->castShadow && light->type != Light::Type::Point;
            sample.importantBias = light->importantBias;
            sample.active = entity.active;
            sample.order = static_cast<u32>(std::min<u64>(entity.order, 0xFFFFFFFFull));
            out.lights.push_back(sample);
        }
        if (const AmbientLight* ambient = entity.Get<AmbientLight>(); ambient != nullptr) {
            if (!entity.active) {
                return;
            }
            if (bestAmbient != nullptr) {
                if (!warnedMultipleAmbient) {
                    warnedMultipleAmbient = true;
                    GS_LOG_WARN("场景: 存在多个启用的 AmbientLight，取创建序靠前者（其余忽略）");
                }
            }
            if (bestAmbient == nullptr || entity.order < bestAmbientOrder) {
                bestAmbient = ambient;
                bestAmbientOrder = static_cast<u32>(std::min<u64>(entity.order, 0xFFFFFFFFull));
            }
        }
    });
    if (bestAmbient != nullptr) {
        out.ambient.present = true;
        out.ambient.sky.zenith = bestAmbient->skyZenith;
        out.ambient.sky.equator = bestAmbient->skyEquator;
        out.ambient.sky.ground = bestAmbient->skyGround;
        out.ambient.sky.intensity = bestAmbient->skyIntensity;
        out.ambient.fog.mode = static_cast<FogMode>(static_cast<int>(bestAmbient->fogMode));
        out.ambient.fog.color = bestAmbient->fogColor;
        out.ambient.fog.start = bestAmbient->fogStart;
        out.ambient.fog.end = bestAmbient->fogEnd;
        out.ambient.fog.density = bestAmbient->fogDensity;
        out.ambient.exposure = bestAmbient->exposure;
    }
}

void Scene::Clear() {
    // 先让每个组件收到 OnDetach，再整体清空。
    m_Entities.ForEach([](std::unique_ptr<Entity>& entity) {
        entity->ClearComponents();
    });
    m_Entities.Clear();
    // 物理系统是外部持有的非拥有指针：组件已全部清空，继续挂着会留下针对旧实体的悬空状态。
    m_PhysicsSystems.clear();
    m_PendingDestroy.clear();
    m_PendingPhysicsEvents.clear();
    m_NextOrder = 1;
}

// ---- 私有 ----

Sprite Scene::MakeSprite(Entity& entity) {
    const SpriteRenderer& renderer = *entity.Get<SpriteRenderer>();

    Sprite sprite;
    sprite.texture = renderer.texture;
    sprite.position = entity.transform.WorldPosition(); // 中心点（Transform 即中心）
    sprite.rotation = entity.transform.WorldRotation();
    sprite.uv = renderer.uv;
    sprite.tint = renderer.color;
    sprite.layer = static_cast<u8>(std::clamp(renderer.layer, 0, 255));

    // 尺寸：显式 size 优先；否则用纹理原始尺寸（规则收口在 SpriteRenderer::BaseSize）。
    // 最后乘世界缩放——父节点放大 2× 时子精灵必须是 2× 的，这是层级意义的落点。
    sprite.size = renderer.BaseSize() * entity.transform.WorldScale();

    return sprite;
}

void Scene::FlushDestroyQueue() {
    for (const EntityId id : m_PendingDestroy) {
        std::unique_ptr<Entity>* slot = m_Entities.Get(id);
        if (slot == nullptr) {
            continue; // 已被销毁（重复入队）
        }
        Entity* entity = slot->get();

        // 先处理好层级再删：直接删会让两边的指针悬空——
        //   - 父的 children 里留着一个已释放的 Transform；
        //   - 子节点的 parent 指向已释放的 Transform，之后任何世界坐标查询都是
        //     在解引用野指针。
        // 先拷贝 children 再操作：SetParent 会修改这个 vector。
        const std::vector<Transform*> children = entity->transform.GetChildren();
        for (Transform* child : children) {
            child->SetParent(nullptr);
        }
        entity->transform.SetParent(nullptr);

        entity->ClearComponents();
        m_Entities.Destroy(id);
    }
    m_PendingDestroy.clear();
}

} // namespace gs

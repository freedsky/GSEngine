#include "editor/core/EditorActions.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

#include <glm/glm.hpp>

#include "framework/Terrain/Terrain.h"
#include "framework/Terrain/TerrainDataAsset.h"
#include "platform/FileSystem.h"

#include <utility>
#include <vector>

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/quaternion.hpp>

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "editor/core/EditorContext.h"
#include "editor/core/SceneCommands.h"
#include "editor/core/SceneTextureBinder.h"
#include "editor/core/TerrainSceneTools.h"
#include "editor/core/WorldFileService.h"
#include "foundation/World/WorldIndex.h"
#include "framework/Camera.h"
#include "framework/Components.h"
#include "framework/MeshRenderer.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"
#include "framework/physics/Collider2D.h"
#include "framework/physics/Collider3D.h"
#include "framework/physics/Rigidbody2D.h"
#include "framework/physics/Rigidbody3D.h"
#include "foundation/PhysicsFactory.h"
#include "framework/gui/GuiRect.h"
#include "framework/gui/UIButton.h"
#include "framework/gui/UIImage.h"
#include "framework/gui/UILayout.h"
#include "framework/gui/UIRoot.h"
#include "framework/gui/UIScrollRect.h"
#include "framework/gui/UISlider.h"
#include "framework/gui/UIStackLayout.h"
#include "framework/gui/UISystem.h"
#include "framework/gui/UIText.h"
#include "framework/gui/UIToggle.h"

namespace gs::editor {
namespace {

// 结构变更统一套路：先兑现延迟销毁（保证快照与真实状态一致），再截 before。
// includeRuntimeUid=true：快照带瞬时 "_uid" 字段，结构撤销/重做整场重载后实体身份不变，
// 撤销栈里更早的字段/Transform 命令仍能按 uid 找回原实体（M15.3 验收修复）。
std::string TakeStructureSnapshot(gs::Scene& scene) {
    scene.FlushPendingDestroy();
    return gs::SceneSerializer::SaveToString(scene, true);
}

void PushStructureCommand(EditorContext& ctx, const char* displayName, std::string before,
                          std::string after) {
    ctx.undo.Push(std::make_unique<SceneStructureCommand>(*ctx.scene, &ctx.engine.resources,
                                                          displayName, std::move(before),
                                                          std::move(after)));
}

// 打开 / 新建 / 重载后的统一收尾：选中与撤销历史都对应旧场景，必须清。
void ResetEditingState(EditorContext& ctx) {
    // 场景结构整体更换：UI 运行时状态（M2 起含 hover/press/focus）不能沿用旧实体。
    gs::gui::UISystem::Reset();
    ctx.terrainEdit.ResetRuntime();
    ctx.selection.Clear();
    ctx.undo.Clear();
    ctx.undo.MarkSaved();
    ctx.statusError.clear();
    if (ctx.terrainSystem != nullptr && ctx.terrainSystem->IsComponentMode()) {
        ctx.terrainSystem->OnSceneRebuilt();
    }
}

// 世界流送内部实体（M16.4 cell 根 / R2 地形渲染 chunk；world_terrain 为旧通道兼容）：
// 不可删除/改名/改显隐/改父、不参与拾取与层级显示。
bool IsWorldInternalEntity(const gs::Entity& entity) {
    return entity.tag == "world_cell" || entity.tag == "terrain_chunk" ||
           entity.tag == "world_terrain";
}

// 找场景里最早的 UIRoot（创建序最小）；没有返回 nullptr。
gs::Entity* FindFirstCanvas(gs::Scene& scene) {
    gs::Entity* best = nullptr;
    scene.ForEachEntity([&best](gs::Entity& entity) {
        if (!entity.Has<gs::gui::UIRoot>()) {
            return;
        }
        if (best == nullptr || entity.order < best->order) {
            best = &entity;
        }
    });
    return best;
}

void AddDefaultLayout(gs::Entity& entity, const glm::vec2& anchorMin,
                      const glm::vec2& anchorMax, const glm::vec4& offset,
                      const glm::vec2& pivot) {
    auto& layout = entity.Add<gs::gui::UILayout>();
    layout.anchorMin = anchorMin;
    layout.anchorMax = anchorMax;
    layout.offset = offset;
    layout.pivot = pivot;
}

gs::Entity& AddUIEntity(gs::Scene& scene, const char* name, const glm::vec2& anchorMin,
                        const glm::vec2& anchorMax, const glm::vec4& offset,
                        const glm::vec2& pivot) {
    gs::Entity& entity = scene.CreateEntity(name);
    AddDefaultLayout(entity, anchorMin, anchorMax, offset, pivot);
    return entity;
}

// 确保场景里有一个 Canvas：没有则新建 UIRoot + 铺满父级的 UILayout（Overlay，保持旧行为）。
gs::Entity& EnsureCanvas(gs::Scene& scene) {
    if (gs::Entity* existing = FindFirstCanvas(scene)) {
        return *existing;
    }
    gs::Entity& canvas = CreateCanvasEntity(scene, false, EditorSceneViewInfo{});
    GS_LOG_INFO("编辑器: 场景没有 UIRoot，自动创建 Canvas");
    return canvas;
}

glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback) {
    const float len = glm::length(v);
    return len > 1.0e-5f ? v / len : fallback;
}

} // namespace

gs::Entity& CreateCanvasEntity(gs::Scene& scene, bool worldSpace,
                               const EditorSceneViewInfo& sceneView) {
    gs::Entity& canvas = scene.CreateEntity("Canvas");
    auto& root = canvas.Add<gs::gui::UIRoot>();
    AddDefaultLayout(canvas, glm::vec2{0.0f, 0.0f}, glm::vec2{1.0f, 1.0f},
                     gs::gui::StretchOffset(0.0f, 0.0f, 0.0f, 0.0f),
                     glm::vec2{0.5f, 0.5f});
    if (!worldSpace) {
        return canvas;
    }
    root.renderMode = gs::gui::UIRootRenderMode::WorldSpace;
    // 摆位唯一真相 = 画布实体 Transform：置于当前视图中心；3D 视图正对相机（画布 +Z 法线 =
    // 相机 back），2D 视图 rot=0。worldScale 保持 UIRoot 默认值。
    const glm::vec3 center = sceneView.valid ? sceneView.center : glm::vec3{0.0f};
    canvas.transform.SetLocalPosition(glm::vec3{center.x, center.y, sceneView.view3D ? center.z : 0.0f});
    if (sceneView.valid && sceneView.view3D) {
        const glm::vec3 right = SafeNormalize(sceneView.right, glm::vec3{1.0f, 0.0f, 0.0f});
        const glm::vec3 up = SafeNormalize(sceneView.up, glm::vec3{0.0f, 1.0f, 0.0f});
        glm::vec3 normal = SafeNormalize(sceneView.normal, glm::vec3{0.0f, 0.0f, 1.0f});
        // 退化/不垂直输入时正交化，保证是纯旋转矩阵（glm::quat_cast 要求）。
        const glm::vec3 orthoUp = SafeNormalize(up - right * glm::dot(up, right), glm::vec3{0.0f, 1.0f, 0.0f});
        normal = SafeNormalize(glm::cross(right, orthoUp), normal);
        const glm::mat3 basis{right, orthoUp, normal};
        canvas.transform.SetLocalRotation(glm::normalize(glm::quat_cast(basis)));
    } else {
        canvas.transform.SetLocalRotation(0.0f);
    }
    return canvas;
}

// R2.4：确保当前场景绑定组件模式 TerrainSystem（编辑器默认关流送：全 tile 驻留看全貌）。
void EnsureTerrainSystem(EditorContext& ctx) {
    if (ctx.scene == nullptr) {
        return;
    }
    if (ctx.terrainSystem == nullptr) {
        ctx.terrainSystem = std::make_unique<gs::TerrainSystem>();
        ctx.terrainSystem->Bind(*ctx.scene, &ctx.engine.resources);
        ctx.terrainSystem->SetStreamingEnabled(false);
        return;
    }
    if (!ctx.terrainSystem->IsBound() || !ctx.terrainSystem->IsComponentMode()) {
        if (ctx.terrainSystem->IsBound()) {
            ctx.terrainSystem->Unbind();
        }
        ctx.terrainSystem->Bind(*ctx.scene, &ctx.engine.resources);
        ctx.terrainSystem->SetStreamingEnabled(false);
    }
}

// ---- 文件 -------------------------------------------------------------------

bool OpenScene(EditorContext& ctx, const std::string& path) {
    if (!ctx.IsEditable()) {
        return false;
    }
    // R2.4 统一入口：.world 按扩展名自动走世界打开（场景分片流送 + 地形组件）。
    if (IsWorldFilePath(path)) {
        return OpenWorldEditor(ctx, path);
    }
    if (ctx.worldHost != nullptr) {
        CloseWorldEditor(ctx);
    }
    if (!ctx.files.Open(path, &ctx.engine.resources)) {
        return false;
    }
    ResetEditingState(ctx);
    EnsureTerrainSystem(ctx);
    return true;
}

bool ReloadScene(EditorContext& ctx) {
    if (!ctx.IsEditable()) {
        return false;
    }
    if (ctx.worldHost != nullptr) {
        CloseWorldEditor(ctx);
    }
    if (!ctx.files.Reload(&ctx.engine.resources)) {
        return false;
    }
    ResetEditingState(ctx);
    EnsureTerrainSystem(ctx);
    return true;
}

void NewScene(EditorContext& ctx) {
    if (!ctx.IsEditable()) {
        return;
    }
    if (ctx.worldHost != nullptr) {
        CloseWorldEditor(ctx);
    }
    ctx.files.New();
    ResetEditingState(ctx);
    EnsureTerrainSystem(ctx);
}

bool SaveScene(EditorContext& ctx) {
    if (!ctx.IsEditable()) {
        return false;
    }
    if (ctx.worldHost != nullptr) {
        return SaveWorld(ctx);
    }
    if (!ctx.files.HasPath()) {
        return false; // 调用方（RequestSave / 菜单）负责转另存为
    }
    if (!ctx.files.Save()) {
        ctx.statusError = "保存失败（详见控制台日志）";
        return false;
    }
    // R2：纯场景保存时一并回写地形资产脏 tile（世界包由 SaveWorld 串联）。
    if (ctx.terrainSystem != nullptr && ctx.terrainSystem->IsComponentMode()) {
        std::string terrainError;
        if (!ctx.terrainSystem->SaveDirtyAssets(&terrainError)) {
            ctx.statusError = "保存地形资产失败（详见控制台日志）";
            GS_LOG_ERROR("编辑器: {}", terrainError);
            return false;
        }
    }
    ctx.undo.MarkSaved();
    ctx.statusError.clear();
    return true;
}

bool SaveSceneAs(EditorContext& ctx, const std::string& rawInput) {
    if (!ctx.IsEditable()) {
        return false;
    }
    if (ctx.worldHost != nullptr) {
        ctx.statusError = "世界模式不支持另存为（用 world.save 写回当前世界）";
        return false;
    }
    if (!ctx.files.SaveAs(rawInput)) {
        ctx.statusError = "另存为失败（详见控制台日志）";
        return false;
    }
    if (ctx.terrainSystem != nullptr && ctx.terrainSystem->IsComponentMode()) {
        std::string terrainError;
        if (!ctx.terrainSystem->SaveDirtyAssets(&terrainError)) {
            ctx.statusError = "保存地形资产失败（详见控制台日志）";
            GS_LOG_ERROR("编辑器: {}", terrainError);
            return false;
        }
    }
    ctx.undo.MarkSaved();
    ctx.statusError.clear();
    ++ctx.projectRefreshSerial; // 项目面板下次绘制时刷新缓存，看到新文件
    return true;
}

void RequestNewScene(EditorContext& ctx) {
    if (!ctx.IsEditable()) {
        return;
    }
    if (ctx.IsDirty()) {
        ctx.requestNewConfirm = true;
        return;
    }
    NewScene(ctx);
}

void RequestSave(EditorContext& ctx) {
    if (!ctx.IsEditable()) {
        return;
    }
    if (ctx.worldHost != nullptr) {
        SaveWorld(ctx);
        return;
    }
    if (ctx.files.HasPath()) {
        SaveScene(ctx);
        return;
    }
    ctx.requestSaveAs = true;
}

// ---- 世界（M16.4）----------------------------------------------------------

bool OpenWorldEditor(EditorContext& ctx, const std::string& worldPath) {
    if (!ctx.IsEditable() || ctx.scene == nullptr) {
        return false;
    }
    if (worldPath.empty()) {
        ctx.statusError = "打开世界失败：路径为空";
        return false;
    }
    // 先解析路径并校验清单可读：失败时保持当前场景/世界不变，不再先清空再报错。
    std::string resolveError;
    const std::string resolved = ResolveWorldPath(worldPath, &resolveError);
    if (resolved.empty()) {
        ctx.statusError = "打开世界失败: " +
                          (resolveError.empty() ? worldPath : resolveError);
        GS_LOG_WARN("编辑器: {}", ctx.statusError);
        return false;
    }
    gs::WorldIndex index;
    {
        std::string parseError;
        if (!gs::WorldIndex::Load(resolved, index, &parseError)) {
            ctx.statusError = "打开世界失败: " + resolved +
                              (parseError.empty() ? std::string{} : "（" + parseError + "）");
            GS_LOG_WARN("编辑器: {}", ctx.statusError);
            return false;
        }
    }
    std::string worldName = resolved;
    {
        const std::size_t slash = worldName.find_last_of("/\\");
        if (slash != std::string::npos) {
            worldName = worldName.substr(slash + 1);
        }
        const std::size_t dot = worldName.find_last_of('.');
        if (dot != std::string::npos) {
            worldName = worldName.substr(0, dot);
        }
        if (worldName.empty()) {
            worldName = "world";
        }
    }
    // R2.3/R2.4 统一地形准备：旧包（仅 TERRAIN 段）离线迁移出资产并注入地形实体；
    // 新格式包（ENTITIES 含 Terrain 组件实体）不注入，实体随流送挂载。
    WorldTerrainOpenInfo terrainInfo;
    std::string terrainError;
    if (!PrepareWorldTerrainForOpen(resolved, worldName, &terrainInfo, &terrainError)) {
        ctx.statusError = "打开世界失败: 地形准备失败" +
                          (terrainError.empty() ? std::string{} : "（" + terrainError + "）");
        GS_LOG_ERROR("编辑器: {}", ctx.statusError);
        return false;
    }
    if (ctx.worldHost != nullptr) {
        CloseWorldEditor(ctx);
    }
    ctx.files.New();
    ResetEditingState(ctx);

    // R2.4/R2-G：编辑器默认关流送——实体侧全挂载（环半径覆盖全部 cell 清单 + 高预算），
    // 地形侧 TerrainSystem::SetStreamingEnabled(false)（全部 tile 驻留）。
    gs::StreamConfig editorConfig = ctx.worldStreamConfig;
    int maxCoord = 0;
    for (const gs::WorldCellEntry& entry : index.cells) {
        maxCoord = std::max(maxCoord, std::max(std::abs(entry.coord.x), std::abs(entry.coord.y)));
    }
    editorConfig.loadRadius = std::max(editorConfig.loadRadius, maxCoord + 8);
    editorConfig.unloadRadius = std::max(editorConfig.unloadRadius, editorConfig.loadRadius + 1);
    editorConfig.unloadDelaySec = 0.0f;
    editorConfig.budget.entitiesPerFrame = std::max(editorConfig.budget.entitiesPerFrame, 4096);
    editorConfig.budget.gpuResourcesPerFrame =
        std::max(editorConfig.budget.gpuResourcesPerFrame, 512);
    editorConfig.budget.packagesPerFrame = std::max(editorConfig.budget.packagesPerFrame, 128);

    auto host = std::make_unique<gs::WorldHost>(editorConfig);
    // 抽取模式：数据已离线迁移到资产；运行时忽略旧包 TERRAIN 段（不建 world_terrain 实体、不写回）。
    host->SetTerrainExtractCallback(
        [](const CellCoord&, const gs::TerrainTileData&) {});
    if (!host->Open(resolved, *ctx.scene, &ctx.engine.resources)) {
        ctx.statusError = "打开世界失败: " + resolved;
        GS_LOG_ERROR("编辑器: 打开世界失败: {}", resolved);
        return false;
    }
    ctx.worldHost = std::move(host);

    gs::EntityId terrainEntityId{};
    if (terrainInfo.injectTerrainEntity) {
        gs::Entity& terrainEntity = ctx.scene->CreateEntity(worldName, "terrain");
        terrainEntity.transform.SetLocalPosition(glm::vec3{0.0f, 0.0f, 0.0f});
        gs::Terrain& terrainComp = terrainEntity.Add<gs::Terrain>();
        terrainComp.assetPath = terrainInfo.assetRel;
        terrainComp.tileMin = terrainInfo.tileMin;
        terrainComp.tileMax = terrainInfo.tileMax;
        terrainComp.gridOffset = CellCoord{0, 0};
        terrainEntityId = terrainEntity.id;
    }

    EnsureTerrainSystem(ctx);
    ctx.terrainEdit.ResetRuntime();
    ctx.terrainEdit.SetEnabled(false);
    ctx.worldPath = resolved;
    if (terrainEntityId != EntityId{}) {
        ctx.selection.Select(terrainEntityId);
    }
    ctx.statusError.clear();
    GS_LOG_INFO("编辑器: 已打开世界 {}（{} cell，{}）", resolved, index.CellCount(),
                terrainInfo.injectTerrainEntity
                    ? ("旧包迁移地形资产 " + terrainInfo.assetRel)
                    : (terrainInfo.hasTerrainEntity ? std::string{"地形实体随流送加载"}
                                                    : std::string{"无地形"}));
    return true;
}

void CloseWorldEditor(EditorContext& ctx) {
    if (ctx.worldHost == nullptr) {
        return;
    }
    if (ctx.terrainEdit.IsStroking()) {
        ctx.terrainEdit.CancelStroke(ctx.worldHost.get(), ctx.terrainSystem.get());
    }
    ctx.terrainEdit.ResetRuntime();
    ctx.terrainEdit.SetEnabled(false);
    if (ctx.terrainSystem != nullptr) {
        ctx.terrainSystem->Unbind();
        ctx.terrainSystem.reset();
    }
    ctx.worldHost->Close();
    ctx.worldHost.reset();
    ctx.worldPath.clear();
    // 撤销栈里可能有地形笔刷命令（持有宿主/地形指针）：关闭世界时一并清空。
    ctx.undo.Clear();
    ctx.undo.MarkSaved();
    GS_LOG_INFO("编辑器: 已关闭世界编辑模式");
}

bool SaveWorld(EditorContext& ctx, std::string* error) {
    if (ctx.worldHost == nullptr) {
        return false;
    }
    if (ctx.terrainEdit.IsStroking()) {
        (void)ctx.terrainEdit.EndStroke(*ctx.worldHost, ctx.terrainSystem.get(), &ctx.undo);
    }
    std::string err;
    if (!ctx.worldHost->Save(&err)) {
        ctx.statusError = "保存世界失败（详见控制台日志）";
        if (error != nullptr) {
            *error = err;
        }
        return false;
    }
    if (ctx.terrainSystem != nullptr && ctx.terrainSystem->IsComponentMode()) {
        if (!ctx.terrainSystem->SaveDirtyAssets(&err)) {
            ctx.statusError = "保存地形资产失败（详见控制台日志）";
            if (error != nullptr) {
                *error = err;
            }
            return false;
        }
    }
    ctx.undo.MarkSaved();
    ctx.statusError.clear();
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

// ---- 撤销 / 重做 -------------------------------------------------------------

bool UndoAction(EditorContext& ctx) {
    if (!ctx.IsEditable() || !ctx.undo.CanUndo()) {
        return false;
    }
    if (ctx.terrainEdit.IsStroking()) {
        ctx.terrainEdit.CancelStroke(ctx.worldHost.get(), ctx.terrainSystem.get());
    }
    const std::string name = ctx.undo.UndoName();
    // 结构命令整场重载场景文本；其余命令（字段/Transform/地形笔刷/地形平移）只改局部数据，
    // 不需要（也不应该）销毁重建全部地形 chunk（R2 验收：撤销不再卡顿）。
    const bool needsRebuild = ctx.undo.UndoNeedsSceneRebuild();
    if (!ctx.undo.Undo()) {
        return false;
    }
    if (ctx.worldHost != nullptr) {
        // M16.4：先按旧快照标脏（字段/Transform 撤销的差异），再从当前场景显式重挂
        // （结构撤销是整场重载，cell 根/地形实体的 id 可能恰好复用，不能只靠 id 失效检测）。
        (void)ctx.worldHost->SyncAfterEdit();
        ctx.worldHost->OnSceneRebuilt();
    }
    if (needsRebuild && ctx.terrainSystem != nullptr && ctx.terrainSystem->IsComponentMode()) {
        ctx.terrainSystem->OnSceneRebuilt();
    }
    // 结构命令会把场景整份重载（实体 id 全部重排）：失效的选中由 Prune 剔除。
    ctx.selection.Prune(*ctx.scene);
    if (ctx.worldHost != nullptr) {
        ctx.worldHost->SyncSelectionPins(ctx.selection.All());
    }
    GS_LOG_INFO("编辑器: 已撤销 '{}'", name);
    return true;
}

bool RedoAction(EditorContext& ctx) {
    if (!ctx.IsEditable() || !ctx.undo.CanRedo()) {
        return false;
    }
    if (ctx.terrainEdit.IsStroking()) {
        ctx.terrainEdit.CancelStroke(ctx.worldHost.get(), ctx.terrainSystem.get());
    }
    const std::string name = ctx.undo.RedoName();
    const bool needsRebuild = ctx.undo.RedoNeedsSceneRebuild();
    if (!ctx.undo.Redo()) {
        return false;
    }
    if (ctx.worldHost != nullptr) {
        (void)ctx.worldHost->SyncAfterEdit();
        ctx.worldHost->OnSceneRebuilt();
    }
    if (needsRebuild && ctx.terrainSystem != nullptr && ctx.terrainSystem->IsComponentMode()) {
        ctx.terrainSystem->OnSceneRebuilt();
    }
    ctx.selection.Prune(*ctx.scene);
    if (ctx.worldHost != nullptr) {
        ctx.worldHost->SyncSelectionPins(ctx.selection.All());
    }
    GS_LOG_INFO("编辑器: 已重做 '{}'", name);
    return true;
}

// ---- 实体 -------------------------------------------------------------------

EntityId CreateEmptyEntity(EditorContext& ctx) {
    if (!ctx.IsEditable()) {
        return EntityId{};
    }
    const std::string before = TakeStructureSnapshot(*ctx.scene);
    gs::Entity& entity = ctx.scene->CreateEntity("Entity");
    // 默认放在画面左上角内侧（世界原点在视图左上角，放 (0,0) 会被裁掉一半），
    // 创建后立刻能在场景视图看到十字选中标记。
    entity.transform.SetLocalPosition(glm::vec2{64.0f, 64.0f});
    const std::string after = TakeStructureSnapshot(*ctx.scene);
    PushStructureCommand(ctx, "创建空实体", before, after);
    ctx.selection.Select(entity.id);
    GS_LOG_INFO("编辑器: 创建空实体 '{}'", entity.name);
    return entity.id;
}

EntityId CreateSpriteEntity(EditorContext& ctx) {
    if (!ctx.IsEditable()) {
        return EntityId{};
    }
    const std::string before = TakeStructureSnapshot(*ctx.scene);
    gs::Entity& entity = ctx.scene->CreateEntity("Sprite");
    entity.transform.SetLocalPosition(glm::vec2{96.0f, 96.0f});
    auto& sprite = entity.Add<gs::SpriteRenderer>();
    // 默认给个可见的纯白方块：无纹理且 size=0 时 Scene::MakeSprite 会退化成 1×1，
    // 新对象就"看不见"了（验收要求"立即出现在场景视图"）。
    sprite.size = glm::vec2{64.0f, 64.0f};
    sprite.color = glm::vec4{1.0f, 1.0f, 1.0f, 1.0f};
    const std::string after = TakeStructureSnapshot(*ctx.scene);
    PushStructureCommand(ctx, "创建 2D 对象", before, after);
    ctx.selection.Select(entity.id);
    GS_LOG_INFO("编辑器: 创建 2D 对象 '{}'", entity.name);
    return entity.id;
}

EntityId CreateTerrainEntity(EditorContext& ctx, const std::string& rawName, int tilesX,
                             int tilesY, float fillHeight) {
    if (!ctx.IsEditable() || ctx.scene == nullptr) {
        return EntityId{};
    }
    if (ctx.terrainSystem == nullptr || !ctx.terrainSystem->IsBound()) {
        EnsureTerrainSystem(ctx);
    }
    if (!std::isfinite(fillHeight)) {
        ctx.statusError = "创建地形失败：初始高度非法";
        return EntityId{};
    }
    tilesX = std::clamp(tilesX, 1, 64);
    tilesY = std::clamp(tilesY, 1, 64);
    std::string name;
    for (const char ch : rawName) {
        const bool okChar = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                            (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        name.push_back(okChar ? ch : '_');
    }
    while (!name.empty() && name.front() == '_') {
        name.erase(name.begin());
    }
    if (name.empty()) {
        name = "terrain";
    }
    const std::string assetRel = "terrains/" + name;
    const std::string assetDir = gs::TerrainDataAsset::ResolveDir(assetRel);
    if (gs::FileSystem::Exists(assetDir + "/terrain.json")) {
        ctx.statusError = "创建地形失败：地形资产 '" + assetRel + "' 已存在（请换一个名称）";
        GS_LOG_WARN("编辑器: {}", ctx.statusError);
        return EntityId{};
    }
    const CellCoord tileMin{-tilesX / 2, -tilesY / 2};
    const CellCoord tileMax{tileMin.x + tilesX - 1, tileMin.y + tilesY - 1};
    const std::string before = TakeStructureSnapshot(*ctx.scene);
    std::string error;
    if (!gs::TerrainDataAsset::Create(assetDir, name, tileMin, tileMax, fillHeight, &error)) {
        ctx.statusError = "创建地形失败：" +
                          (error.empty() ? std::string{"写入地形资产失败"} : error);
        return EntityId{};
    }
    gs::Entity& entity = ctx.scene->CreateEntity(name, "terrain");
    entity.transform.SetLocalPosition(glm::vec3{0.0f, 0.0f, 0.0f});
    gs::Terrain& component = entity.Add<gs::Terrain>();
    component.assetPath = assetRel;
    component.tileMin = tileMin;
    component.tileMax = tileMax;
    component.gridOffset = CellCoord{0, 0};
    const std::string after = TakeStructureSnapshot(*ctx.scene);
    PushStructureCommand(ctx, "创建地形", before, after);
    ctx.selection.Select(entity.id);
    if (ctx.terrainSystem != nullptr && ctx.terrainSystem->IsComponentMode()) {
        ctx.terrainSystem->SetActiveTerrain(entity.id);
    }
    ctx.statusError.clear();
    GS_LOG_INFO("编辑器: 创建地形 '{}'（{}×{} tile，初始高度 {:.2f} m，资产 {}）", name, tilesX,
                tilesY, static_cast<double>(fillHeight), assetRel);
    return entity.id;
}

EntityId CreateMeshEntity(EditorContext& ctx, MeshEntityKind kind) {
    if (!ctx.IsEditable()) {
        return EntityId{};
    }
    const std::string before = TakeStructureSnapshot(*ctx.scene);
    const bool isBox = kind == MeshEntityKind::Box;
    gs::Entity& entity = ctx.scene->CreateEntity(isBox ? "Cube" : "Plane");
    // 兜底 3D 相机看向原点（见 SceneViewPanel）：新建对象放在原点即可见。
    entity.transform.SetLocalPosition(glm::vec3{0.0f, 0.0f, 0.0f});
    auto& renderer = entity.Add<gs::MeshRenderer>();
    renderer.primitive = isBox ? gs::MeshRenderer::Primitive::Box : gs::MeshRenderer::Primitive::Plane;
    renderer.size = isBox ? glm::vec3{1.0f, 1.0f, 1.0f} : glm::vec3{2.0f, 1.0f, 2.0f};
    renderer.color = isBox ? glm::vec4{0.92f, 0.92f, 0.96f, 1.0f}
                           : glm::vec4{0.75f, 0.80f, 0.75f, 1.0f};
    // 运行时资源（网格/纹理）不随序列化保存：创建后立刻回填，否则首帧不渲染。
    SceneTextureBinder::BindEntity(entity, ctx.engine.resources);
    const std::string after = TakeStructureSnapshot(*ctx.scene);
    PushStructureCommand(ctx, "创建 3D 对象", before, after);
    ctx.selection.Select(entity.id);
    ctx.statusError.clear();
    GS_LOG_INFO("编辑器: 创建 3D 对象 '{}'（{}）", entity.name,
                gs::MeshRenderer::PrimitiveName(renderer.primitive));
    return entity.id;
}

EntityId CreateCameraEntity(EditorContext& ctx) {
    if (!ctx.IsEditable()) {
        return EntityId{};
    }
    const std::string before = TakeStructureSnapshot(*ctx.scene);
    gs::Entity& entity = ctx.scene->CreateEntity("Camera");
    // 与兜底 3D 视角同位置：看向原点。Camera 组件约定本地 -Z 为视线方向、+Y 为上。
    const glm::vec3 eye{0.0f, 2.5f, 6.0f};
    const glm::vec3 forward = glm::normalize(-eye);
    const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3{0.0f, 1.0f, 0.0f}));
    const glm::vec3 up = glm::cross(right, forward);
    glm::mat3 basis{1.0f};
    basis[0] = right;    // 本地 +X
    basis[1] = up;       // 本地 +Y
    basis[2] = -forward; // 本地 +Z（相机朝 -Z）
    entity.transform.SetLocalPosition(eye);
    entity.transform.SetLocalRotation(glm::quat_cast(basis));
    entity.Add<gs::Camera>();
    const std::string after = TakeStructureSnapshot(*ctx.scene);
    PushStructureCommand(ctx, "创建相机", before, after);
    ctx.selection.Select(entity.id);
    ctx.statusError.clear();
    GS_LOG_INFO("编辑器: 创建相机 '{}'（Camera 组件，播放时 3D 视图生效）", entity.name);
    return entity.id;
}

EntityId CreatePhysics2DEntity(EditorContext& ctx, Physics2DEntityKind kind) {
    if (!ctx.IsEditable() || ctx.scene == nullptr) {
        return EntityId{};
    }
    const std::string before = TakeStructureSnapshot(*ctx.scene);
    const bool isStatic = kind == Physics2DEntityKind::StaticRectangle;
    gs::Entity& entity = ctx.scene->CreateEntity(isStatic ? "StaticRect" : "DropBox");
    // 静态矩形默认放在 (160,360)，掉落方块在它正上方 (160,120)：默认视角可见，
    // 播放后方块落到矩形上。
    entity.transform.SetLocalPosition(isStatic ? glm::vec2{160.0f, 360.0f}
                                              : glm::vec2{160.0f, 120.0f});
    auto& sprite = entity.Add<gs::SpriteRenderer>();
    sprite.size = isStatic ? glm::vec2{180.0f, 24.0f} : glm::vec2{48.0f, 48.0f};
    sprite.color = isStatic ? glm::vec4{0.32f, 0.38f, 0.46f, 1.0f}
                            : glm::vec4{0.95f, 0.62f, 0.28f, 1.0f};

    auto& body = entity.Add<gs::Rigidbody2D>();
    body.type = isStatic ? gs::Rigidbody2D::Type::Static : gs::Rigidbody2D::Type::Dynamic;
    body.gravityScale = isStatic ? 0.0f : 1.0f;

    auto& collider = entity.Add<gs::Collider2D>();
    collider.shape = gs::ShapeType2D::Box;
    collider.size = sprite.size;
    collider.friction = isStatic ? 0.7f : 0.5f;
    collider.restitution = isStatic ? 0.0f : 0.05f;
    collider.density = 1.0f;

    const std::string after = TakeStructureSnapshot(*ctx.scene);
    PushStructureCommand(ctx, isStatic ? "创建静态物理矩形" : "创建掉落方块", before, after);
    ctx.selection.Select(entity.id);
    ctx.statusError.clear();
    GS_LOG_INFO("编辑器: 创建 2D 物理对象 '{}'（{}）", entity.name,
                isStatic ? "静态物理矩形" : "掉落方块");
    return entity.id;
}

EntityId CreatePhysics3DEntity(EditorContext& ctx, Physics3DEntityKind kind) {
    (void)kind;
    if (!ctx.IsEditable() || ctx.scene == nullptr) {
        return EntityId{};
    }
    const std::string before = TakeStructureSnapshot(*ctx.scene);
    gs::Entity& entity = ctx.scene->CreateEntity("DropCube");
    // 兜底 3D 相机看向原点：悬在原点上方，播放后下落；M17.5 若原点下有驻留地形，
    // 则悬在地形表面 +5 m，便于直接验证地形凹网格碰撞。
    glm::vec3 spawnPosition{0.0f, 3.0f, 0.0f};
    if (ctx.terrainSystem != nullptr) {
        float groundY = 0.0f;
        bool hasGround = ctx.terrainSystem->SampleHeight(0.0f, 0.0f, groundY);
        if (!hasGround && ctx.worldHost != nullptr) {
            const std::vector<gs::CellCoord>& cells = ctx.worldHost->TerrainCells();
            if (!cells.empty()) {
                const float centerX = (static_cast<float>(cells.front().x) + 0.5f) * 16.0f;
                const float centerZ = (static_cast<float>(cells.front().y) + 0.5f) * 16.0f;
                hasGround = ctx.terrainSystem->SampleHeight(centerX, centerZ, groundY);
                if (hasGround) {
                    spawnPosition.x = centerX;
                    spawnPosition.z = centerZ;
                }
            }
        }
        if (hasGround) {
            spawnPosition.y = groundY + 5.0f;
        }
    }
    entity.transform.SetLocalPosition(spawnPosition);
    auto& renderer = entity.Add<gs::MeshRenderer>();
    renderer.primitive = gs::MeshRenderer::Primitive::Box;
    renderer.size = glm::vec3{0.8f, 0.8f, 0.8f};
    renderer.color = glm::vec4{0.95f, 0.62f, 0.28f, 1.0f};
    SceneTextureBinder::BindEntity(entity, ctx.engine.resources);

    auto& body = entity.Add<gs::Rigidbody3D>();
    body.type = gs::Rigidbody3D::Type::Dynamic;
    body.gravityScale = 1.0f;

    auto& collider = entity.Add<gs::Collider3D>();
    collider.shape = gs::ShapeType3D::Box;
    collider.size = glm::vec3{0.8f, 0.8f, 0.8f};
    collider.friction = 0.5f;
    collider.restitution = 0.05f;
    collider.density = 1.0f;

    const std::string after = TakeStructureSnapshot(*ctx.scene);
    PushStructureCommand(ctx, "创建掉落立方体", before, after);
    ctx.selection.Select(entity.id);
    ctx.statusError.clear();
    GS_LOG_INFO("编辑器: 创建 3D 物理对象 '{}'（掉落立方体）", entity.name);
    return entity.id;
}

bool TogglePhysicsWireframe(EditorContext& ctx) {
    ctx.physicsWireframeVisible = !ctx.physicsWireframeVisible;
    GS_LOG_INFO("编辑器物理: 线框显示切换为 {}", ctx.physicsWireframeVisible ? "显示" : "隐藏");
    return ctx.physicsWireframeVisible;
}

EntityId CreateUIElement(EditorContext& ctx, UIElementKind kind, EntityId parentHint) {
    if (!ctx.IsEditable() || ctx.scene == nullptr) {
        return EntityId{};
    }

    const std::string before = TakeStructureSnapshot(*ctx.scene);
    gs::Scene& scene = *ctx.scene;
    gs::Entity* created = nullptr;
    const char* displayName = "创建 UI 元素";
    const char* kindLabel = "UI 元素";

    if (kind == UIElementKind::Canvas || kind == UIElementKind::CanvasWorldSpace) {
        const bool worldSpace = (kind == UIElementKind::CanvasWorldSpace);
        created = &CreateCanvasEntity(scene, worldSpace, ctx.sceneView);
        displayName = "创建 UI 画布";
        kindLabel = worldSpace ? "世界画布" : "画布";
    } else {
        // 优先挂到右键命中的 UI 实体下；否则找现有 Canvas，没有则自动补建。
        gs::Entity* parent = nullptr;
        if (!parentHint.IsNull()) {
            gs::Entity* hint = scene.Find(parentHint);
            if (hint != nullptr && (hint->Has<gs::gui::UILayout>() || hint->Has<gs::gui::UIRoot>())) {
                parent = hint;
            }
        }
        if (parent == nullptr) {
            parent = &EnsureCanvas(scene);
        }

        switch (kind) {
        case UIElementKind::Image: {
            gs::Entity& entity =
                AddUIEntity(scene, "Image", glm::vec2{0.5f, 0.5f}, glm::vec2{0.5f, 0.5f},
                            gs::gui::FixedOffset(-80.0f, -32.0f, 160.0f, 64.0f),
                            glm::vec2{0.5f, 0.5f});
            entity.Add<gs::gui::UIImage>();
            created = &entity;
            displayName = "创建 UI 图片";
            kindLabel = "图片";
            break;
        }
        case UIElementKind::Text: {
            gs::Entity& entity =
                AddUIEntity(scene, "Text", glm::vec2{0.0f, 0.0f}, glm::vec2{0.0f, 0.0f},
                            gs::gui::FixedOffset(24.0f, 24.0f, 240.0f, 32.0f),
                            glm::vec2{0.0f, 0.0f});
            auto& text = entity.Add<gs::gui::UIText>();
            text.text = "New Text";
            text.fontPath = kDefaultUIFontPath;
            text.size = 16.0f;
            text.align = gs::TextAlign::Left;
            text.color = glm::vec4{1.0f, 1.0f, 1.0f, 1.0f};
            created = &entity;
            displayName = "创建 UI 文本";
            kindLabel = "文本";
            break;
        }
        case UIElementKind::ToggleGroup: {
            gs::Entity& entity =
                AddUIEntity(scene, "ToggleGroup", glm::vec2{0.0f, 0.0f}, glm::vec2{1.0f, 1.0f},
                            gs::gui::StretchOffset(0.0f, 0.0f, 0.0f, 0.0f),
                            glm::vec2{0.5f, 0.5f});
            entity.Add<gs::gui::UIToggleGroup>();
            created = &entity;
            displayName = "创建 UI 开关组";
            kindLabel = "开关组";
            break;
        }
        case UIElementKind::Button: {
            gs::Entity& entity =
                AddUIEntity(scene, "Button", glm::vec2{0.5f, 0.5f}, glm::vec2{0.5f, 0.5f},
                            gs::gui::FixedOffset(-70.0f, -22.0f, 140.0f, 44.0f),
                            glm::vec2{0.5f, 0.5f});
            entity.Add<gs::gui::UIButton>();
            created = &entity;
            displayName = "创建 UI 按钮";
            kindLabel = "按钮";
            break;
        }
        case UIElementKind::Toggle: {
            gs::Entity& entity =
                AddUIEntity(scene, "Toggle", glm::vec2{0.5f, 0.5f}, glm::vec2{0.5f, 0.5f},
                            gs::gui::FixedOffset(-16.0f, 44.0f, 32.0f, 32.0f),
                            glm::vec2{0.5f, 0.5f});
            entity.Add<gs::gui::UIToggle>();
            created = &entity;
            displayName = "创建 UI 开关";
            kindLabel = "开关";
            break;
        }
        case UIElementKind::Slider: {
            gs::Entity& entity =
                AddUIEntity(scene, "Slider", glm::vec2{0.5f, 0.5f}, glm::vec2{0.5f, 0.5f},
                            gs::gui::FixedOffset(-100.0f, 96.0f, 200.0f, 20.0f),
                            glm::vec2{0.5f, 0.5f});
            entity.Add<gs::gui::UISlider>();
            created = &entity;
            displayName = "创建 UI 滑条";
            kindLabel = "滑条";
            break;
        }
        case UIElementKind::StackLayout: {
            gs::Entity& entity =
                AddUIEntity(scene, "StackLayout", glm::vec2{0.5f, 0.5f}, glm::vec2{0.5f, 0.5f},
                            gs::gui::FixedOffset(-160.0f, -170.0f, 320.0f, 340.0f),
                            glm::vec2{0.5f, 0.5f});
            auto& stack = entity.Add<gs::gui::UIStackLayout>();
            stack.direction = gs::gui::UIStackDirection::Vertical;
            stack.spacing = 8.0f;
            stack.padding = glm::vec4{12.0f, 12.0f, 12.0f, 12.0f};
            stack.childAlignment = gs::gui::UIStackAlignment::UpperLeft;
            created = &entity;
            displayName = "创建 UI 布局组";
            kindLabel = "布局组";
            break;
        }
        case UIElementKind::ScrollRect: {
            gs::Entity& entity =
                AddUIEntity(scene, "ScrollRect", glm::vec2{0.5f, 0.5f}, glm::vec2{0.5f, 0.5f},
                            gs::gui::FixedOffset(-180.0f, -140.0f, 360.0f, 280.0f),
                            glm::vec2{0.5f, 0.5f});
            auto& scroll = entity.Add<gs::gui::UIScrollRect>();
            scroll.horizontal = false;
            scroll.vertical = true;
            scroll.wheelStep = 48.0f;
            auto& image = entity.Add<gs::gui::UIImage>();
            image.texturePath = kDefaultUIThemePanelPath;
            image.sliced = true;
            image.border = glm::vec4{16.0f, 16.0f, 16.0f, 16.0f};
            image.color = glm::vec4{0.16f, 0.18f, 0.22f, 0.94f};
            created = &entity;
            displayName = "创建 UI 滚动区";
            kindLabel = "滚动区";
            break;
        }
        case UIElementKind::Empty:
        default: {
            gs::Entity& entity =
                AddUIEntity(scene, "UI Node", glm::vec2{0.0f, 0.0f}, glm::vec2{1.0f, 1.0f},
                            gs::gui::StretchOffset(0.0f, 0.0f, 0.0f, 0.0f),
                            glm::vec2{0.5f, 0.5f});
            created = &entity;
            displayName = "创建 UI 节点";
            kindLabel = "空 UI 节点";
            break;
        }
        }

        created->transform.SetParent(&parent->transform);
    }

    const std::string after = TakeStructureSnapshot(scene);
    PushStructureCommand(ctx, displayName, before, after);
    ctx.selection.Select(created->id);
    ctx.statusError.clear();

    // 运行时资源不随序列化保存：新文本立刻绑定默认字体图集，创建后即可见。
    if (created->Has<gs::gui::UIText>() || created->Has<gs::gui::UIImage>() ||
        created->Has<gs::gui::UIRoot>()) {
        SceneTextureBinder::BindEntity(*created, ctx.engine.resources);
    }

    GS_LOG_INFO("编辑器: 创建 UI {} '{}'", kindLabel, created->name);
    return created->id;
}

bool DeleteEntity(EditorContext& ctx, EntityId id) {
    if (!ctx.IsEditable()) {
        return false;
    }
    gs::Entity* entity = ctx.scene->Find(id);
    if (entity == nullptr) {
        return false;
    }
    if (IsWorldInternalEntity(*entity)) {
        GS_LOG_WARN("编辑器: '{}' 是世界流送内部实体，不能删除", entity->name);
        return false;
    }
    const std::string name = entity->name;
    const bool isTerrain = entity->Has<gs::Terrain>();
    if (isTerrain) {
        GS_LOG_WARN("编辑器: 删除地形实体 '{}'（地形资产文件保留在 assets/terrains/，不自动删除）", name);
        // R2 验收修复：地形 chunk 是挂在地形实体下的内部子实体（不序列化）。Scene 销毁父实体时
        // 会把子实体解父保留为根实体，若不先清理，TerrainSystem 尚未回收前它们会继续渲染
        // （用户现象「删除地形后地形还在画」）。删除前同步清理该地形的 chunk/驻留记录/绑定。
        if (ctx.terrainSystem != nullptr && ctx.terrainSystem->IsComponentMode()) {
            ctx.terrainSystem->RemoveTerrain(id);
        }
    }

    const std::string before = TakeStructureSnapshot(*ctx.scene);
    ctx.scene->DestroyEntity(id);
    // DestroyEntity 只是入队：紧接 FlushPendingDestroy 让删除立即生效（C6），
    // 同时让 before/after 快照真正反映差异；子节点由 FlushDestroyQueue 恢复成根。
    ctx.scene->FlushPendingDestroy();
    const std::string after = TakeStructureSnapshot(*ctx.scene);
    if (before == after) {
        return false;
    }
    PushStructureCommand(ctx, "删除实体", before, after);
    ctx.selection.Prune(*ctx.scene);
    GS_LOG_INFO("编辑器: 删除实体 '{}'", name);
    return true;
}

EntityId DuplicateEntity(EditorContext& ctx, EntityId id) {
    if (!ctx.IsEditable()) {
        return EntityId{};
    }
    // 先截快照（内部会 FlushPendingDestroy），再取源实体：避免源实体正好在
    // 待销毁队列里、被 Flush 释放后还拿旧指针。
    const std::string before = TakeStructureSnapshot(*ctx.scene);
    gs::Entity* source = ctx.scene->Find(id);
    if (source == nullptr) {
        return EntityId{};
    }

    const std::string copyName = source->name + " 副本";
    gs::Entity& copy = ctx.scene->CreateEntity(copyName, source->tag);
    copy.active = source->active;
    copy.transform.SetLocalPosition(source->transform.GetLocalPosition());
    copy.transform.SetLocalRotation(source->transform.GetLocalQuat());
    copy.transform.SetLocalScale(source->transform.GetLocalScale());
    // 深拷贝组件：统一走 组件 ToJson → 工厂 CreateComponent → FromJson，
    // 不依赖任何 Clone() 接口；新组件类型只要可序列化就自动获得复制能力。
    for (const auto& component : source->Components()) {
        if (component == nullptr) {
            continue;
        }
        const std::string typeName{component->TypeName()};
        std::unique_ptr<gs::Component> clone = gs::SceneSerializer::CreateComponent(typeName);
        if (clone == nullptr) {
            GS_LOG_WARN("编辑器: 复制实体时跳过未注册组件 '{}'", typeName);
            continue;
        }
        nlohmann::json data;
        component->ToJson(data);
        if (!clone->FromJson(data)) {
            GS_LOG_WARN("编辑器: 复制实体时组件 '{}' 数据非法，已跳过", typeName);
            continue;
        }
        copy.Add(std::move(clone)); // Add(unique_ptr) 内部调 OnAttach
    }
    const std::string after = TakeStructureSnapshot(*ctx.scene);
    PushStructureCommand(ctx, "复制实体", before, after);
    ctx.selection.Select(copy.id);
    GS_LOG_INFO("编辑器: 复制实体 '{}' → '{}'", source->name, copyName);
    return copy.id;
}

bool RenameEntity(EditorContext& ctx, EntityId id, const std::string& newName) {
    if (!ctx.IsEditable()) {
        return false;
    }
    gs::Entity* entity = ctx.scene->Find(id);
    if (entity == nullptr || entity->name == newName) {
        return false;
    }
    if (IsWorldInternalEntity(*entity)) {
        GS_LOG_WARN("编辑器: '{}' 是世界流送内部实体，不能改名", entity->name);
        return false;
    }
    const std::string oldName = entity->name;
    entity->name = newName; // 控件/调用方已写入值：Push 登记即可
    ctx.undo.Push(std::make_unique<EntityNameCommand>(*ctx.scene, id, oldName, newName));
    GS_LOG_INFO("编辑器: 重命名 '{}' → '{}'", oldName, newName);
    return true;
}

bool SetEntityActive(EditorContext& ctx, EntityId id, bool active) {
    if (!ctx.IsEditable()) {
        return false;
    }
    gs::Entity* entity = ctx.scene->Find(id);
    if (entity == nullptr || entity->active == active) {
        return false;
    }
    if (IsWorldInternalEntity(*entity)) {
        GS_LOG_WARN("编辑器: '{}' 是世界流送内部实体，不能修改显隐", entity->name);
        return false;
    }
    const bool before = entity->active;
    entity->active = active;
    ctx.undo.Push(std::make_unique<EntityActiveCommand>(*ctx.scene, id, before, active));
    GS_LOG_INFO("编辑器: 实体 '{}' {}", entity->name, active ? "启用" : "禁用");
    return true;
}

bool DetachEntityToRoot(EditorContext& ctx, EntityId id) {
    if (!ctx.IsEditable()) {
        return false;
    }
    gs::Entity* entity = ctx.scene->Find(id);
    if (entity == nullptr || entity->transform.IsRoot()) {
        return false;
    }
    if (IsWorldInternalEntity(*entity)) {
        GS_LOG_WARN("编辑器: '{}' 是世界流送内部实体，不能设为根", entity->name);
        return false;
    }
    const std::string before = TakeStructureSnapshot(*ctx.scene);
    entity = ctx.scene->Find(id); // FlushPendingDestroy 后重新取一次（防御：指向同一堆对象）
    if (entity == nullptr || entity->transform.IsRoot()) {
        return false;
    }
    entity->transform.SetParent(nullptr);
    const std::string after = TakeStructureSnapshot(*ctx.scene);
    PushStructureCommand(ctx, "设为根", before, after);
    GS_LOG_INFO("编辑器: 实体 '{}' 设为根", entity->name);
    return true;
}

// ---- 播放 -------------------------------------------------------------------

namespace {

void StartPlayPhysics(EditorContext& ctx) {
    TeardownPlayPhysics(ctx);
    if (ctx.scene == nullptr) {
        return;
    }
    gs::PhysicsSettings2D settings2D{};
    settings2D.fixedDt = ctx.engine.fixedDt;
    settings2D.maxSubSteps = ctx.engine.maxFixedSteps;
    ctx.physicsWorld2D = gs::CreatePhysicsWorld2D(settings2D);
    if (ctx.physicsWorld2D == nullptr) {
        GS_LOG_ERROR("编辑器物理: 2D 物理世界创建失败，本次播放不推进 2D 物理");
    } else {
        ctx.physicsSystem2D =
            std::make_unique<gs::PhysicsSystem2D>(ctx.physicsWorld2D.get(), settings2D);
        ctx.scene->AddPhysicsSystem(ctx.physicsSystem2D.get());
        GS_LOG_INFO("编辑器物理: 播放开始，已挂载 2D 物理（gravity=({:.2f}, {:.2f}) px/s^2，fixedDt={:.5f}s，maxSubSteps={}）",
                    settings2D.gravity.x, settings2D.gravity.y, settings2D.fixedDt,
                    settings2D.maxSubSteps);
    }

    gs::PhysicsSettings3D settings{};
    settings.fixedDt = ctx.engine.fixedDt;
    settings.maxSubSteps = ctx.engine.maxFixedSteps;
    ctx.physicsWorld3D = gs::CreatePhysicsWorld3D(settings);
    if (ctx.physicsWorld3D == nullptr) {
        GS_LOG_ERROR("编辑器物理: 3D 物理世界创建失败，本次播放不推进 3D 物理");
    } else {
        ctx.physicsCharacterBridge3D =
            gs::CreatePhysicsCharacterBridge3D(ctx.physicsWorld3D.get());
        if (ctx.physicsCharacterBridge3D == nullptr) {
            GS_LOG_ERROR("编辑器物理: 3D 角色桥接创建失败，本次播放 CharacterController3D 不生效");
        }
        ctx.physicsSystem3D = std::make_unique<gs::PhysicsSystem3D>(
            ctx.physicsWorld3D.get(), settings, ctx.physicsCharacterBridge3D.get());
        ctx.scene->AddPhysicsSystem(ctx.physicsSystem3D.get());
        GS_LOG_INFO("编辑器物理: 播放开始，已挂载 3D 物理（gravity=({:.2f}, {:.2f}, {:.2f}) m/s^2，fixedDt={:.5f}s，maxSubSteps={}，characterBridge={}）",
                    settings.gravity.x, settings.gravity.y, settings.gravity.z,
                    settings.fixedDt, settings.maxSubSteps,
                    ctx.physicsCharacterBridge3D != nullptr ? "JoltCharacterBridge" : "无");
    }
}

} // namespace

bool PlayStart(EditorContext& ctx) {
    if (ctx.play.IsRunning()) {
        return false;
    }
    if (ctx.terrainEdit.IsStroking()) {
        ctx.terrainEdit.CancelStroke(ctx.worldHost.get(), ctx.terrainSystem.get());
    }
    if (!ctx.play.Play(*ctx.scene, ctx.selection, ctx.undo)) {
        return false;
    }
    // M16.4：播放期冻结流送（不提交/不卸载/不自动标脏），停止后重挂。
    if (ctx.worldHost != nullptr) {
        ctx.worldHost->SetFrozen(true);
        // Play() 已清空选中：同步清掉选中 pin，避免播放/停止日志残留「选中 pin 1 cell」。
        ctx.worldHost->SyncSelectionPins(ctx.selection.All());
    }
    StartPlayPhysics(ctx);
    // M17.5：播放快照之后挂接地形静态凹网格碰撞，避免大网格进入快照/场景存档；
    // PlayStop 整场还原快照时随之清除。
    const int terrainColliders =
        ctx.terrainSystem != nullptr ? ctx.terrainSystem->SyncTerrainColliders() : 0;
    if (terrainColliders > 0) {
        GS_LOG_INFO("编辑器物理: 已为 {} 个驻留地形实体挂接静态凹三角网格碰撞（concave_mesh）",
                    terrainColliders);
    }
    return true;
}

void PlayPause(EditorContext& ctx) {
    ctx.play.Pause();
}

void PlayResume(EditorContext& ctx) {
    ctx.play.Resume();
}

void PlayStep(EditorContext& ctx) {
    ctx.play.Step(*ctx.scene, ctx.engine.fixedDt);
}

bool PlayStop(EditorContext& ctx) {
    if (!ctx.play.Stop(*ctx.scene, &ctx.engine.resources, ctx.selection, ctx.undo)) {
        return false;
    }
    TeardownPlayPhysics(ctx);
    if (ctx.worldHost != nullptr) {
        // 停止=整场重载回播放前快照：解冻并按当前场景重挂流送运行态（脏 cell 常驻保留）。
        ctx.worldHost->SetFrozen(false);
        ctx.worldHost->OnSceneRebuilt();
        ctx.worldHost->SyncSelectionPins(ctx.selection.All());
    }
    if (ctx.terrainSystem != nullptr && ctx.terrainSystem->IsComponentMode()) {
        ctx.terrainSystem->OnSceneRebuilt();
    }
    return true;
}

void TeardownPlayPhysics(EditorContext& ctx) {
    const bool hadPhysics2D =
        ctx.physicsWorld2D != nullptr || ctx.physicsSystem2D != nullptr;
    const bool hadPhysics3D = ctx.physicsWorld3D != nullptr ||
                              ctx.physicsCharacterBridge3D != nullptr ||
                              ctx.physicsSystem3D != nullptr;
    if (ctx.scene != nullptr && ctx.physicsSystem2D != nullptr) {
        ctx.scene->RemovePhysicsSystem(ctx.physicsSystem2D.get());
    }
    if (ctx.scene != nullptr && ctx.physicsSystem3D != nullptr) {
        ctx.scene->RemovePhysicsSystem(ctx.physicsSystem3D.get());
    }
    ctx.physicsSystem2D.reset();
    ctx.physicsSystem3D.reset();
    ctx.physicsCharacterBridge3D.reset();
    ctx.physicsWorld2D.reset();
    ctx.physicsWorld3D.reset();
    if (ctx.scene != nullptr) {
        (void)ctx.scene->DrainPhysicsEvents();
    }
    if (hadPhysics2D || hadPhysics3D) {
        GS_LOG_INFO("编辑器物理: 已释放播放期{}物理世界与系统",
                    hadPhysics2D && hadPhysics3D ? " 2D/3D " : (hadPhysics2D ? " 2D " : " 3D "));
    }
}

// ---- 动作表（M4.2）----------------------------------------------------------

const std::vector<EditorActionEntry>& EditorActionTable() {
    // 顺序即匹配优先级：Shift+F5 与 F5 互斥（shift 精确比较），Ctrl+Shift+S 与 Ctrl+S 同理。
    static const std::vector<EditorActionEntry> kTable = {
        {EditorActionId::NewScene, "新建场景", "Ctrl+N", Key::N, true, false},
        {EditorActionId::OpenScene, "打开场景…", "Ctrl+O", Key::O, true, false},
        {EditorActionId::OpenWorld, "打开世界…", "", Key::Unknown, false, false},
        {EditorActionId::Save, "保存", "Ctrl+S", Key::S, true, false},
        {EditorActionId::SaveAs, "另存为…", "Ctrl+Shift+S", Key::S, true, true},
        {EditorActionId::CloseWorld, "关闭世界", "", Key::Unknown, false, false},
        {EditorActionId::Undo, "撤销", "Ctrl+Z", Key::Z, true, false},
        {EditorActionId::Redo, "重做", "Ctrl+Y", Key::Y, true, false},
        {EditorActionId::Duplicate, "复制选中", "Ctrl+D", Key::D, true, false},
        {EditorActionId::Delete, "删除选中", "Delete", Key::Delete, false, false},
        {EditorActionId::Play, "播放/恢复", "F5", Key::F5, false, false},
        {EditorActionId::Pause, "暂停", "F6", Key::F6, false, false},
        {EditorActionId::Step, "单步（1/60 秒）", "F10", Key::F10, false, false},
        {EditorActionId::Stop, "停止", "Shift+F5", Key::F5, false, true},
        {EditorActionId::Focus, "聚焦选中", "F", Key::F, false, false},
    };
    return kTable;
}

const EditorActionEntry* FindEditorAction(EditorActionId id) {
    for (const EditorActionEntry& entry : EditorActionTable()) {
        if (entry.id == id) {
            return &entry;
        }
    }
    return nullptr;
}

bool IsActionEnabled(const EditorContext& ctx, EditorActionId id) {
    const bool editable = ctx.IsEditable();
    const bool hasSelection = ctx.selection.HasSelection();
    switch (id) {
        case EditorActionId::NewScene:
        case EditorActionId::OpenScene:
        case EditorActionId::OpenWorld:
        case EditorActionId::Save:
            return editable;
        case EditorActionId::SaveAs:
            // M16.5：世界模式不支持另存为（导出走 world.pack），菜单禁用且快捷键不触发。
            return editable && !ctx.IsWorldMode();
        case EditorActionId::CloseWorld:
            return editable && ctx.IsWorldMode();
        case EditorActionId::Undo:
            return editable && ctx.undo.CanUndo();
        case EditorActionId::Redo:
            return editable && ctx.undo.CanRedo();
        case EditorActionId::Duplicate:
        case EditorActionId::Delete:
            return editable && hasSelection;
        case EditorActionId::Play:
            // 停止态 → 播放；暂停态 → 恢复（F5 兼任）；播放中不可用。
            return !ctx.play.IsPlaying();
        case EditorActionId::Pause:
            return ctx.play.IsPlaying();
        case EditorActionId::Step:
            return ctx.play.CanStep();
        case EditorActionId::Stop:
            return ctx.play.IsRunning();
        case EditorActionId::Focus:
            return hasSelection && ctx.scene != nullptr &&
                   ctx.scene->Find(ctx.selection.Primary()) != nullptr;
    }
    return false;
}

void InvokeAction(EditorContext& ctx, EditorActionId id) {
    if (!IsActionEnabled(ctx, id)) {
        return;
    }
    const EntityId primary = ctx.selection.Primary();
    switch (id) {
        case EditorActionId::NewScene:
            RequestNewScene(ctx);
            break;
        case EditorActionId::OpenScene:
            ctx.requestOpenScene = true;
            break;
        case EditorActionId::OpenWorld:
            ctx.requestOpenWorld = true;
            break;
        case EditorActionId::CloseWorld:
            CloseWorldEditor(ctx);
            NewScene(ctx);
            break;
        case EditorActionId::Save:
            RequestSave(ctx);
            break;
        case EditorActionId::SaveAs:
            ctx.requestSaveAs = true;
            break;
        case EditorActionId::Undo:
            UndoAction(ctx);
            break;
        case EditorActionId::Redo:
            RedoAction(ctx);
            break;
        case EditorActionId::Duplicate:
            DuplicateEntity(ctx, primary);
            break;
        case EditorActionId::Delete:
            DeleteEntity(ctx, primary);
            break;
        case EditorActionId::Play:
            if (ctx.play.IsPaused()) {
                PlayResume(ctx);
            } else {
                PlayStart(ctx);
            }
            break;
        case EditorActionId::Pause:
            PlayPause(ctx);
            break;
        case EditorActionId::Step:
            PlayStep(ctx);
            break;
        case EditorActionId::Stop:
            PlayStop(ctx);
            break;
        case EditorActionId::Focus:
            ctx.requestFocusSelection = true;
            break;
    }
}

bool HandleEditorShortcut(EditorContext& ctx, Key key, bool ctrl, bool shift) {
    if (ctrl && shift && key == Key::Z) { // Ctrl+Shift+Z = 重做（与 Ctrl+Y 并存）
        if (IsActionEnabled(ctx, EditorActionId::Redo)) {
            InvokeAction(ctx, EditorActionId::Redo);
        }
        return true;
    }
    for (const EditorActionEntry& entry : EditorActionTable()) {
        if (entry.key != key || entry.ctrl != ctrl || entry.shift != shift) {
            continue;
        }
        if (IsActionEnabled(ctx, entry.id)) {
            InvokeAction(ctx, entry.id);
        }
        return true;
    }
    return false;
}

// ---- 拖拽改父 / 引用资源（M4.3）-----------------------------------------------

bool ReparentEntity(EditorContext& ctx, EntityId child, EntityId newParent) {
    if (!ctx.IsEditable() || child.IsNull()) {
        return false;
    }
    const std::string before = TakeStructureSnapshot(*ctx.scene);
    gs::Entity* childEntity = ctx.scene->Find(child);
    if (childEntity == nullptr) {
        return false;
    }
    if (IsWorldInternalEntity(*childEntity)) {
        GS_LOG_WARN("编辑器: '{}' 是世界流送内部实体，不能改父", childEntity->name);
        return false;
    }
    gs::Transform* newParentTransform = nullptr;
    if (!newParent.IsNull()) {
        gs::Entity* parentEntity = ctx.scene->Find(newParent);
        if (parentEntity == nullptr) {
            return false;
        }
        newParentTransform = &parentEntity->transform;
    }
    if (childEntity->transform.GetParent() == newParentTransform) {
        return false; // 父级没变
    }
    // 反成环：newParent 是自己或自己的后代 → 拒绝（UI 在拖放前已不提示，这里是硬保证）。
    for (const gs::Transform* t = newParentTransform; t != nullptr; t = t->GetParent()) {
        if (t == &childEntity->transform) {
            GS_LOG_WARN("编辑器: 拒绝改父（不能把 '{}' 挂到自己的后代下）", childEntity->name);
            return false;
        }
    }

    // 改父前记录世界位置（xyz），改父后反算局部位置 → 画面位置不动。
    const glm::vec3 worldBefore = childEntity->transform.WorldPosition3D();
    childEntity->transform.SetParent(newParentTransform);
    if (newParentTransform != nullptr) {
        const glm::mat4 inverseParent = glm::inverse(newParentTransform->WorldMatrix());
        const glm::vec4 local =
            inverseParent * glm::vec4{worldBefore.x, worldBefore.y, worldBefore.z, 1.0f};
        childEntity->transform.SetLocalPosition(glm::vec3{local.x, local.y, local.z});
    } else {
        childEntity->transform.SetLocalPosition(worldBefore);
    }
    ctx.scene->RefreshTransforms();

    const std::string after = TakeStructureSnapshot(*ctx.scene);
    if (before == after) {
        return false;
    }
    PushStructureCommand(ctx, newParent.IsNull() ? "设为根" : "拖拽改父", before, after);
    GS_LOG_INFO("编辑器: 实体 '{}' 改父 → {}（保持世界位置）", childEntity->name,
                newParent.IsNull() ? "根" : "新父级");
    return true;
}

bool AssignAssetToSelected(EditorContext& ctx, const std::string& assetPath) {
    if (!ctx.IsEditable() || assetPath.empty() || ctx.scene == nullptr) {
        return false;
    }
    gs::Entity* entity = ctx.scene->Find(ctx.selection.Primary());
    if (entity == nullptr) {
        ctx.statusError = "引用资源失败：没有选中实体";
        return false;
    }
    auto* sprite = entity->Get<gs::SpriteRenderer>();
    if (sprite == nullptr) {
        ctx.statusError = "引用资源失败：选中实体没有 SpriteRenderer";
        return false;
    }
    nlohmann::json before = nlohmann::json::object();
    sprite->ToJson(before);
    sprite->texturePath = assetPath;
    nlohmann::json after = nlohmann::json::object();
    sprite->ToJson(after);
    if (before == after) {
        return true;
    }
    ctx.undo.Push(std::make_unique<ComponentFieldCommand>(*ctx.scene, &ctx.engine.resources,
                                                          entity->id, "SpriteRenderer", before,
                                                          after, "引用资源"));
    SceneTextureBinder::BindEntity(*entity, ctx.engine.resources);
    ctx.statusError.clear();
    GS_LOG_INFO("编辑器: 实体 '{}' 的纹理引用为 '{}'", entity->name, assetPath);
    return true;
}

} // namespace gs::editor

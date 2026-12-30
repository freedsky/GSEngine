#include "editor/core/PlayModeController.h"

#include <cmath>
#include <utility>

#include "core/Log.h"
#include "editor/core/SceneTextureBinder.h"
#include "editor/core/Selection.h"
#include "editor/core/UndoStack.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"
#include "framework/gui/UISystem.h"
#include "scripting/ScriptSystem.h"

namespace gs::editor {

bool PlayModeController::Play(gs::Scene& scene, Selection& selection, UndoStack& undo) {
    (void)undo;
    if (m_State != PlayState::Stopped) {
        return false;
    }

    // 快照必须与"此刻看到的场景"一致：先把排队中的延迟销毁兑现掉，
    // 否则已被删除但未落地的实体会被一起存进快照、Stop 时"复活"。
    scene.FlushPendingDestroy();

    // S3.7：进播放前导出脚本字段快照并重置脚本运行态（时间归零、清残留实例）。
    gs::ScriptSystem::Instance().FlushSnapshots(scene);
    gs::ScriptSystem::Instance().ResetSceneState();

    // M16.4：快照带 "_uid"——播放往返后实体身份不变（世界模式下 WorldHost 按 uid 认领
    // 流送实体，与结构撤销同一口径）；普通场景只是额外保留 uid，行为不变。
    std::string snapshot = gs::SceneSerializer::SaveToString(scene, true);
    if (snapshot.empty()) {
        GS_LOG_ERROR("播放模式: 无法生成场景快照，保持编辑状态");
        return false;
    }

    m_Snapshot = std::move(snapshot);
    gs::gui::UISystem::Reset();
    selection.Clear();
    m_State = PlayState::Playing;
    GS_LOG_INFO("播放模式: 开始播放（快照 {} 字节）", m_Snapshot.size());
    return true;
}

void PlayModeController::Pause() {
    if (m_State == PlayState::Playing) {
        m_State = PlayState::Paused;
        GS_LOG_INFO("播放模式: 已暂停");
    }
}

void PlayModeController::Resume() {
    if (m_State == PlayState::Paused) {
        m_State = PlayState::Playing;
        GS_LOG_INFO("播放模式: 继续播放");
    }
}

void PlayModeController::Step(gs::Scene& scene, float stepSeconds) {
    if (m_State != PlayState::Paused) {
        return;
    }
    const float dt = (std::isfinite(stepSeconds) && stepSeconds > 0.0f)
                         ? stepSeconds
                         : kStepSeconds;
    scene.Update(dt);
}

bool PlayModeController::Stop(gs::Scene& scene, gs::ResourceManager* resources,
                              Selection& selection, UndoStack& undo) {
    if (m_State == PlayState::Stopped) {
        return true;
    }

    // S3.7：停播先销毁脚本实例（OnDisable/OnDestroy）并重置脚本时间，
    // 再按播放前快照还原场景——播放期改动的字段随快照回滚。
    gs::ScriptSystem::Instance().ResetSceneState();

    std::string error;
    if (!gs::SceneSerializer::LoadFromString(scene, m_Snapshot, &error)) {
        // 保留现场与快照：不丢用户数据、不改状态，允许重试或手工处理。
        GS_LOG_ERROR("播放模式: 停止失败——快照无法还原（{}），当前场景与播放状态保持不变",
                     error);
        return false;
    }

    if (resources != nullptr) {
        SceneTextureBinder::Bind(scene, *resources);
    }
    scene.RefreshTransforms();

    // 快照还原后实体 id 全部重排：选中与撤销命令里存的旧 EntityId 都已失效，必须清。
    // UI 运行时交互状态同样不能跨场景代次存活（M1 至少清掉视口，下一帧由场景视图重注入）。
    gs::gui::UISystem::Reset();
    selection.Clear();
    undo.Clear();
    m_Snapshot.clear();
    m_State = PlayState::Stopped;
    GS_LOG_INFO("播放模式: 已停止并还原到播放前快照");
    return true;
}

} // namespace gs::editor

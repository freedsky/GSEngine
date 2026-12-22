#pragma once

#include <string>

namespace gs {
class ResourceManager;
class Scene;
}

namespace gs::editor {

class Selection;
class UndoStack;

enum class PlayState { Stopped, Playing, Paused };

// ---- PlayModeController -----------------------------------------------------
// 原地播放（不复制场景）：进入播放时把当前场景序列化成一份 JSON 快照；
// 播放期间由 EditorLayer::OnUpdate 调 Scene::Update（编辑态唯一会调 Update 的地方）；
// 停止时用快照 LoadFromString 回滚，并清空选中与撤销栈（实体 id 已全部重排）。
//
// 职责边界：只认 Scene / Selection / UndoStack / ResourceManager，不碰 imgui、不认识面板。
// 回滚失败（理论上快照同进程同版本不会失败）保留现场与快照、记 ERROR，不静默丢数据。
class PlayModeController {
public:
    static constexpr float kStepSeconds = 1.0f / 60.0f; // 单步步长：对齐引擎固定步长

    // 进入播放：FlushPendingDestroy → SaveToString 快照 → 清空选中。失败返回 false 且状态保持 Stopped。
    // （undo 目前不在此清空：撤销历史留到 Stop 回滚之后统一清，避免"进播放"就丢历史。）
    bool Play(gs::Scene& scene, Selection& selection, UndoStack& undo);

    // Playing → Paused / Paused → Playing；其余状态空操作。
    void Pause();
    void Resume();

    // 单步：仅 Paused 时有效，推进一帧（默认固定 1/60 秒；调用方可传 EngineContext.fixedDt）。
    void Step(gs::Scene& scene, float stepSeconds = kStepSeconds);

    // 停止：从快照还原场景 + 纹理回填 + RefreshTransforms + 清空选中/撤销栈。
    // 还原失败：保留现场与快照、记 ERROR，返回 false，状态不变。
    bool Stop(gs::Scene& scene, gs::ResourceManager* resources, Selection& selection,
              UndoStack& undo);

    [[nodiscard]] PlayState State() const noexcept { return m_State; }
    [[nodiscard]] bool IsPlaying() const noexcept { return m_State == PlayState::Playing; }
    [[nodiscard]] bool IsPaused() const noexcept { return m_State == PlayState::Paused; }
    [[nodiscard]] bool IsRunning() const noexcept { return m_State != PlayState::Stopped; }
    [[nodiscard]] bool CanStep() const noexcept { return m_State == PlayState::Paused; }

private:
    PlayState m_State = PlayState::Stopped;
    std::string m_Snapshot;
};

} // namespace gs::editor

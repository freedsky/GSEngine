#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace gs::editor {

// ---- Command ----------------------------------------------------------------
// 一次可撤销的编辑。命令内部只存实体运行时身份 uid（Entity::uid）+ JSON/文本快照，
// 绝不存 Entity*/Component*（场景重载后指针失效；uid 由结构快照的 "_uid" 还原，
// 结构撤销/重做后仍能找回同一实体，找不到时最多退化为"这条命令空操作"）。
//
// 两类命令（实现见 SceneCommands.h）：
//   - 字段命令（ComponentFieldCommand / TransformCommand / EntityNameCommand /
//     EntityActiveCommand）：调用方已经把值写进场景（控件拖完/按完），走 UndoStack::Push；
//   - 结构命令（SceneStructureCommand）：整份场景文本快照，Undo/Redo 都是 LoadFromString；
//     首次变更通常也由调用方直接做掉后 Push（保住新建实体的 id / 选择），Execute 留给
//     "命令自己负责首次应用" 的场景（Redo 即首次应用）。
class Command {
public:
    virtual ~Command() = default;

    virtual void Undo() = 0;
    virtual void Redo() = 0;

    // 菜单显示"撤销 XXX"用；返回静态串或命令内部持久的串（命令活着期间有效）。
    [[nodiscard]] virtual const char* Name() const = 0;

    // 撤销/重做后是否需要调用方重建场景运行态（如 TerrainSystem::OnSceneRebuilt）。
    // 只有整场重载场景文本的结构命令（SceneStructureCommand）需要；字段级/地形笔刷/
    // 地形平移等局部命令默认 false，避免每次撤销都销毁重建全部地形 chunk。
    [[nodiscard]] virtual bool NeedsSceneRebuild() const noexcept { return false; }

    // 返回 true 表示已吸收 other（同类型、连续的合并，如连续拖同一滑条），other 被丢弃。
    // 首版靠"一次拖拽 = 一条命令"（控件停用才提交）天然不产生连续同字段命令，默认不合并。
    virtual bool MergeWith(const Command& other) {
        (void)other;
        return false;
    }
};

// ---- UndoStack --------------------------------------------------------------
// 两条入口（写清区别，避免漏执行或重复执行）：
//   - Execute(cmd)：压栈并**立即**调用 cmd->Redo()（命令自己应用状态）；
//   - Push(cmd)：**值已由调用方写入场景**（控件已改组件、或调用方刚做完结构变更），
//     只入栈登记，撤销时调 Undo() 回退、重做时调 Redo() 重新应用。
//
// Revision：每次入栈 / 撤销 / 重做都 +1（Clear 不重置，单调递增），
// MarkSaved() 把当前 Revision 记为存档点；IsDirty() = Revision != 存档点。
// 这样"保存后撤销再重做回原样"会重新变脏，但"播放停止回滚快照"（只 Clear 不改 Revision）
// 能保留播放前的 Dirty 状态。
class UndoStack {
public:
    static constexpr std::size_t kDefaultMaxDepth = 256;

    explicit UndoStack(std::size_t maxDepth = kDefaultMaxDepth);

    UndoStack(const UndoStack&) = delete;
    UndoStack& operator=(const UndoStack&) = delete;

    void Execute(std::unique_ptr<Command> cmd);
    void Push(std::unique_ptr<Command> cmd);

    // 撤销 / 重做栈顶一条。空栈返回 false。
    bool Undo();
    bool Redo();

    [[nodiscard]] bool CanUndo() const noexcept { return !m_Undo.empty(); }
    [[nodiscard]] bool CanRedo() const noexcept { return !m_Redo.empty(); }
    [[nodiscard]] const char* UndoName() const noexcept;
    [[nodiscard]] const char* RedoName() const noexcept;
    // 下一条将被撤销/重做的命令是否需要场景运行态重建（空栈返回 false）。
    [[nodiscard]] bool UndoNeedsSceneRebuild() const noexcept;
    [[nodiscard]] bool RedoNeedsSceneRebuild() const noexcept;

    // 清空撤销/重做历史（打开/新建场景、停止播放后调用）。不重置 Revision 与存档点。
    void Clear();

    void MarkSaved() noexcept { m_SavedRevision = m_Revision; }
    [[nodiscard]] std::uint64_t Revision() const noexcept { return m_Revision; }
    [[nodiscard]] bool IsDirty() const noexcept { return m_Revision != m_SavedRevision; }

    [[nodiscard]] std::size_t UndoDepth() const noexcept { return m_Undo.size(); }
    [[nodiscard]] std::size_t RedoDepth() const noexcept { return m_Redo.size(); }

private:
    std::vector<std::unique_ptr<Command>> m_Undo;
    std::vector<std::unique_ptr<Command>> m_Redo;
    std::size_t m_MaxDepth = kDefaultMaxDepth;
    std::uint64_t m_Revision = 0;
    std::uint64_t m_SavedRevision = 0;
};

} // namespace gs::editor

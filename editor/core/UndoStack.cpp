#include "editor/core/UndoStack.h"

#include <utility>

namespace gs::editor {

UndoStack::UndoStack(std::size_t maxDepth)
    : m_MaxDepth(maxDepth == 0 ? kDefaultMaxDepth : maxDepth) {}

void UndoStack::Execute(std::unique_ptr<Command> cmd) {
    if (cmd == nullptr) {
        return;
    }
    cmd->Redo(); // 首次应用：命令自己把 after 状态写上去
    Push(std::move(cmd));
}

void UndoStack::Push(std::unique_ptr<Command> cmd) {
    if (cmd == nullptr) {
        return;
    }
    if (!m_Undo.empty() && m_Undo.back()->MergeWith(*cmd)) {
        // 已被栈顶吸收：丢弃新命令，清掉重做分支，Revision 仍 +1（确实发生了一次变更）。
        m_Redo.clear();
        ++m_Revision;
        return;
    }
    m_Undo.push_back(std::move(cmd));
    m_Redo.clear(); // 新分支：重做链作废
    if (m_Undo.size() > m_MaxDepth) {
        m_Undo.erase(m_Undo.begin());
    }
    ++m_Revision;
}

bool UndoStack::Undo() {
    if (m_Undo.empty()) {
        return false;
    }
    // 先出栈再调用：命令的 Undo 里若触发重入（理论上不该）不会二次弹出。
    std::unique_ptr<Command> cmd = std::move(m_Undo.back());
    m_Undo.pop_back();
    cmd->Undo();
    m_Redo.push_back(std::move(cmd));
    ++m_Revision;
    return true;
}

bool UndoStack::Redo() {
    if (m_Redo.empty()) {
        return false;
    }
    std::unique_ptr<Command> cmd = std::move(m_Redo.back());
    m_Redo.pop_back();
    cmd->Redo();
    m_Undo.push_back(std::move(cmd));
    ++m_Revision;
    return true;
}

const char* UndoStack::UndoName() const noexcept {
    return (m_Undo.empty() || m_Undo.back() == nullptr) ? "" : m_Undo.back()->Name();
}

const char* UndoStack::RedoName() const noexcept {
    return (m_Redo.empty() || m_Redo.back() == nullptr) ? "" : m_Redo.back()->Name();
}

bool UndoStack::UndoNeedsSceneRebuild() const noexcept {
    return !m_Undo.empty() && m_Undo.back() != nullptr && m_Undo.back()->NeedsSceneRebuild();
}

bool UndoStack::RedoNeedsSceneRebuild() const noexcept {
    return !m_Redo.empty() && m_Redo.back() != nullptr && m_Redo.back()->NeedsSceneRebuild();
}

void UndoStack::Clear() {
    m_Undo.clear();
    m_Redo.clear();
}

} // namespace gs::editor

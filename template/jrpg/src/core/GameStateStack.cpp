#include "core/GameStateStack.h"

#include <algorithm>

namespace jrpg {

const char* GameStateKindName(GameStateKind kind) noexcept {
    switch (kind) {
    case GameStateKind::Title:
        return "title";
    case GameStateKind::Field:
        return "field";
    case GameStateKind::Battle:
        return "battle";
    case GameStateKind::Menu:
        return "menu";
    case GameStateKind::Dialogue:
        return "dialogue";
    }
    return "unknown";
}

GameStateStack::GameStateStack(IGameStateListener* listener) noexcept : m_Listener(listener) {}

void GameStateStack::NotifyEntered(GameStateKind kind) {
    if (m_Listener != nullptr) {
        m_Listener->OnStateEntered(kind);
    }
}

void GameStateStack::NotifySuspended(GameStateKind kind) {
    if (m_Listener != nullptr) {
        m_Listener->OnStateSuspended(kind);
    }
}

void GameStateStack::NotifyResumed(GameStateKind kind) {
    if (m_Listener != nullptr) {
        m_Listener->OnStateResumed(kind);
    }
}

void GameStateStack::NotifyExited(GameStateKind kind) {
    if (m_Listener != nullptr) {
        m_Listener->OnStateExited(kind);
    }
}

void GameStateStack::Push(GameStateKind kind) {
    if (!m_Stack.empty()) {
        NotifySuspended(m_Stack.back());
    }
    m_Stack.push_back(kind);
    NotifyEntered(kind);
}

bool GameStateStack::Pop() {
    if (m_Stack.empty()) {
        return false;
    }
    const GameStateKind exited = m_Stack.back();
    m_Stack.pop_back();
    NotifyExited(exited);
    if (!m_Stack.empty()) {
        NotifyResumed(m_Stack.back());
    }
    return true;
}

bool GameStateStack::Replace(GameStateKind kind) {
    if (m_Stack.empty()) {
        return false;
    }
    const GameStateKind old = m_Stack.back();
    m_Stack.back() = kind;
    NotifyExited(old);
    NotifyEntered(kind);
    return true;
}

bool GameStateStack::PopTo(GameStateKind kind) {
    const auto it = std::find(m_Stack.begin(), m_Stack.end(), kind);
    if (it == m_Stack.end()) {
        return false;
    }
    while (!m_Stack.empty() && m_Stack.back() != kind) {
        (void)Pop();
    }
    return true;
}

void GameStateStack::Clear() {
    while (!m_Stack.empty()) {
        const GameStateKind exited = m_Stack.back();
        m_Stack.pop_back();
        NotifyExited(exited);
    }
}

std::optional<GameStateKind> GameStateStack::Top() const noexcept {
    if (m_Stack.empty()) {
        return std::nullopt;
    }
    return m_Stack.back();
}

bool GameStateStack::Contains(GameStateKind kind) const noexcept {
    return std::find(m_Stack.begin(), m_Stack.end(), kind) != m_Stack.end();
}

} // namespace jrpg

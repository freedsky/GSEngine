#include "core/GameContext.h"

namespace jrpg {

GameContext::GameContext(std::uint64_t rngSeed)
    : m_Random(rngSeed) {}

GameContext::~GameContext() {
    ClearSystems();
}

void GameContext::ClearSystems() noexcept {
    while (!m_Systems.empty()) {
        // unique_ptr 析构会按类型化 deleter 销毁对象；逆序保证后建先毁。
        m_Systems.pop_back();
    }
}

} // namespace jrpg

#include "framework/SceneManager.h"

#include <algorithm>

#include "core/Log.h"
#include "framework/SpriteBatchSceneVisitor.h"
#include "render/Renderer2D.h"

namespace gs {

// ---- 栈操作 ----

void SceneManager::Push(std::unique_ptr<Scene> scene) {
    if (scene != nullptr) {
        m_Stack.push_back(std::move(scene));
    }
}

void SceneManager::Pop() {
    if (!m_Stack.empty()) {
        m_Stack.pop_back();
    }
}

void SceneManager::Replace(std::unique_ptr<Scene> scene) {
    if (scene == nullptr) {
        return;
    }
    if (IsTransitioning()) {
        // 排队换场景会让 m_PendingScene 被覆盖、旧目标泄漏，
        // 状态机也会出现"淡出中换目标"的重入分支。忽略并告警更安全。
        GS_LOG_WARN("SceneManager: 过渡进行中，Replace 请求被忽略");
        return;
    }

    m_PendingScene = std::move(scene);
    m_Transition = SceneTransition::FadeOut;
    m_TransitionTime = 0.0f;
    m_FadeAlpha = 0.0f;
}

// ---- 查询 ----

Scene* SceneManager::Top() noexcept {
    return m_Stack.empty() ? nullptr : m_Stack.back().get();
}

const Scene* SceneManager::Top() const noexcept {
    return m_Stack.empty() ? nullptr : m_Stack.back().get();
}

Scene* SceneManager::At(usize depthFromBottom) noexcept {
    return (depthFromBottom < m_Stack.size()) ? m_Stack[depthFromBottom].get() : nullptr;
}

// ---- 驱动 ----

void SceneManager::Update(float deltaSeconds) {
    AdvanceTransition(deltaSeconds);

    // 从栈顶往下：更新到第一个 blocksUpdate=true 的场景为止（含它自己）。
    // 菜单在上、野外在下：更新菜单 → 它 blocksUpdate → 停，野外因此暂停。
    for (auto it = m_Stack.rbegin(); it != m_Stack.rend(); ++it) {
        (*it)->Update(deltaSeconds);
        if ((*it)->blocksUpdate) {
            break;
        }
    }
}

void SceneManager::Render(IRenderer2D& renderer, Extent2D viewSize) {
    RenderScenes(renderer);
    RenderFade(renderer, viewSize);
}

void SceneManager::RenderScenes(IRenderer2D& renderer) {
    if (m_Stack.empty()) {
        return;
    }

    // 起点：从顶往下**第一个** blocksRender=true 的场景；全是 false 则从栈底开始。
    // 菜单是 false → 这个算法保证底下的野外仍然被画出来（半透明覆盖的语义）。
    usize start = 0;
    for (usize i = m_Stack.size(); i > 0; --i) {
        if (m_Stack[i - 1]->blocksRender) {
            start = i - 1;
            break;
        }
    }
    // 场景栈只持有 2D 绘制能力（多场景淡入淡出属于 2D 游戏宿主）；MeshDrawItem 在此忽略。
    SpriteBatchSceneVisitor visitor(renderer);
    for (usize i = start; i < m_Stack.size(); ++i) {
        m_Stack[i]->CollectDrawables(visitor);
    }
}

void SceneManager::RenderFade(IRenderer2D& renderer, Extent2D viewSize) {
    // 过渡黑幕盖满整块虚拟分辨率。layer=255 保证压在同一批次的所有 UI 之上，
    // 与场景自己的 layer（0..几十）和 UI 层（100~245）都拉开距离。
    if (m_FadeAlpha > 0.0f && !viewSize.IsEmpty()) {
        const glm::vec2 center{static_cast<float>(viewSize.width) * 0.5f,
                               static_cast<float>(viewSize.height) * 0.5f};
        const glm::vec2 size{static_cast<float>(viewSize.width),
                             static_cast<float>(viewSize.height)};
        renderer.DrawQuad(center, size, glm::vec4{0.0f, 0.0f, 0.0f, m_FadeAlpha}, 255, 0);
    }
}

// ---- 私有 ----

void SceneManager::AdvanceTransition(float deltaSeconds) {
    // FadeSeconds 允许运行时被调成 0（瞬间切换），除零会得到 inf/nan 的 alpha。
    const float duration = (FadeSeconds > 0.0f) ? FadeSeconds : 0.0001f;

    switch (m_Transition) {
        case SceneTransition::None:
            return;

        case SceneTransition::FadeOut: {
            m_TransitionTime += deltaSeconds;
            m_FadeAlpha = std::clamp(m_TransitionTime / duration, 0.0f, 1.0f);
            if (m_FadeAlpha >= 1.0f) {
                // 全黑这一刻是唯一的交接点：旧场景销毁、新场景上栈。
                ApplyPendingReplace();
                m_Transition = SceneTransition::FadeIn;
                m_TransitionTime = 0.0f;
                // m_FadeAlpha 保持 1，淡入从这里开始往下走。
            }
            return;
        }

        case SceneTransition::FadeIn: {
            m_TransitionTime += deltaSeconds;
            m_FadeAlpha = 1.0f - std::clamp(m_TransitionTime / duration, 0.0f, 1.0f);
            if (m_FadeAlpha <= 0.0f) {
                m_FadeAlpha = 0.0f;
                m_Transition = SceneTransition::None;
                m_TransitionTime = 0.0f;
            }
            return;
        }
    }
}

void SceneManager::ApplyPendingReplace() {
    if (m_PendingScene == nullptr) {
        return; // 理论上不会发生；防御一下，避免把栈顶删掉却装不进新的
    }
    if (!m_Stack.empty()) {
        m_Stack.pop_back(); // 旧场景在这里析构：实体与组件全量释放
    }
    m_Stack.push_back(std::move(m_PendingScene));
    m_PendingScene.reset();
}

} // namespace gs

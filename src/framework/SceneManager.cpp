#include "framework/SceneManager.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <utility>

#include "core/Log.h"
#include "foundation/PhysicsFactory.h"
#include "framework/SpriteBatchSceneVisitor.h"
#include "framework/physics/PhysicsSystem2D.h"
#include "framework/physics/PhysicsSystem3D.h"
#include "physics/CharacterBridge3D.h"
#include "physics/IPhysicsWorld2D.h"
#include "physics/IPhysicsWorld3D.h"
#include "render/Renderer2D.h"

namespace gs {

// ---- 场景条目：Scene 与随场景挂接/摘除的物理世界 --------------------------
// 成员声明顺序即析构安全顺序（逆序销毁）：system3D → bridge3D → world3D →
// system2D → world2D → scene。DetachPhysics 先摘系统再按同序释放并记日志。
struct SceneManager::Entry {
    std::unique_ptr<Scene> scene;
    std::unique_ptr<IPhysicsWorld2D> world2D;
    std::unique_ptr<PhysicsSystem2D> system2D;
    std::unique_ptr<IPhysicsWorld3D> world3D;
    std::unique_ptr<ICharacterBridge3D> bridge3D;
    std::unique_ptr<PhysicsSystem3D> system3D;

    explicit Entry(std::unique_ptr<Scene> inScene) : scene(std::move(inScene)) {}

    ~Entry() { DetachPhysics(); }

    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;

    void DetachPhysics() {
        if (scene != nullptr) {
            if (system2D != nullptr) {
                scene->RemovePhysicsSystem(system2D.get());
            }
            if (system3D != nullptr) {
                scene->RemovePhysicsSystem(system3D.get());
            }
        }
        const bool had2D = world2D != nullptr || system2D != nullptr;
        const bool had3D = world3D != nullptr || bridge3D != nullptr || system3D != nullptr;
        system3D.reset();
        bridge3D.reset();
        world3D.reset();
        system2D.reset();
        world2D.reset();
        if (scene != nullptr) {
            (void)scene->DrainPhysicsEvents();
        }
        if ((had2D || had3D) && scene != nullptr) {
            GS_LOG_INFO("SceneManager: 场景 '{}' 已摘除物理（{}世界与系统释放）", scene->Name(),
                        had2D && had3D ? "2D/3D " : (had2D ? "2D " : "3D "));
        }
    }
};

SceneManager::SceneManager() = default;

void SceneManager::SetPhysicsFixedStep(float fixedDt, int maxSubSteps) noexcept {
    // 兼容入口：等价于"物理子步 = fixedDt"的 ConfigureTime。
    TimeSettings settings;
    settings.fixedDeltaSeconds = fixedDt;
    settings.physicsSubStepSeconds = fixedDt;
    settings.maxPhysicsSubSteps = maxSubSteps;
    ConfigureTime(settings);
}

void SceneManager::ConfigureTime(const TimeSettings& settings) {
    const double dt = settings.PhysicsSubStep();
    if (!std::isfinite(dt) || !(dt > 0.0) || settings.maxPhysicsSubSteps < 1) {
        GS_LOG_WARN("SceneManager::ConfigureTime 收到非法时间配置（physicsSubStep={:.5f}s, "
                    "maxSubSteps={}），忽略并保持原配置",
                    dt, settings.maxPhysicsSubSteps);
        return;
    }
    m_PhysicsFixedDt = static_cast<float>(dt);
    m_PhysicsMaxSubSteps = settings.maxPhysicsSubSteps;
    GS_LOG_INFO("SceneManager: 物理固定步已配置 physicsSubStep={:.5f}s maxSubSteps={}", dt,
                m_PhysicsMaxSubSteps);
}

SceneManager::~SceneManager() {
    m_PendingScene.reset();
    m_Stack.clear();
    if (m_BackendRetained) {
        ReleasePhysicsBackendGlobals();
        m_BackendRetained = false;
        GS_LOG_INFO("SceneManager: 已释放物理后端全局保活");
    }
}

std::unique_ptr<SceneManager::Entry> SceneManager::MakeEntry(std::unique_ptr<Scene> scene) {
    auto entry = std::make_unique<Entry>(std::move(scene));
    if (entry->scene == nullptr || !m_PhysicsEnabled) {
        return entry;
    }
    // 进程级后端全局保活：首次挂接时持有一份引用，之后 Pop/Replace 期间即使
    // 最后一个场景世界销毁，Jolt Factory/类型注册也不会反初始化再重建。
    if (!m_BackendRetained) {
        RetainPhysicsBackendGlobals();
        m_BackendRetained = true;
        GS_LOG_INFO("SceneManager: 启用物理后端全局保活（跨场景切换不重建进程级后端）");
    }

    Scene& target = *entry->scene;
    PhysicsSettings2D settings2D{};
    settings2D.fixedDt = m_PhysicsFixedDt;
    settings2D.maxSubSteps = m_PhysicsMaxSubSteps;
    entry->world2D = CreatePhysicsWorld2D(settings2D);
    if (entry->world2D == nullptr) {
        GS_LOG_ERROR("SceneManager: 场景 '{}' 2D 物理世界创建失败", target.Name());
    } else {
        entry->system2D =
            std::make_unique<PhysicsSystem2D>(entry->world2D.get(), settings2D);
        target.AddPhysicsSystem(entry->system2D.get());
    }

    PhysicsSettings3D settings3D{};
    settings3D.fixedDt = m_PhysicsFixedDt;
    settings3D.maxSubSteps = m_PhysicsMaxSubSteps;
    entry->world3D = CreatePhysicsWorld3D(settings3D);
    if (entry->world3D == nullptr) {
        GS_LOG_ERROR("SceneManager: 场景 '{}' 3D 物理世界创建失败", target.Name());
    } else {
        entry->bridge3D = CreatePhysicsCharacterBridge3D(entry->world3D.get());
        if (entry->bridge3D == nullptr) {
            GS_LOG_ERROR("SceneManager: 场景 '{}' 3D 角色桥接创建失败", target.Name());
        }
        entry->system3D = std::make_unique<PhysicsSystem3D>(entry->world3D.get(), settings3D,
                                                            entry->bridge3D.get());
        target.AddPhysicsSystem(entry->system3D.get());
    }

    GS_LOG_INFO("SceneManager: 场景 '{}' 已挂接物理（2D={} 3D={}，角色桥接={}）；物理随场景生命周期",
                target.Name(), entry->system2D != nullptr ? "Ok" : "无",
                entry->system3D != nullptr ? "Ok" : "无",
                entry->bridge3D != nullptr ? "JoltCharacterBridge" : "无");
    return entry;
}

// ---- 栈操作 ----

void SceneManager::Push(std::unique_ptr<Scene> scene) {
    if (scene != nullptr) {
        m_Stack.push_back(MakeEntry(std::move(scene)));
    }
}

void SceneManager::PushAdditive(std::unique_ptr<Scene> scene) {
    if (scene == nullptr) {
        return;
    }
    // 叠加语义：参与更新与渲染，但不阻断下层场景（不暂停、不遮挡）。
    scene->blocksUpdate = false;
    scene->blocksRender = false;
    GS_LOG_INFO("SceneManager: 以 additive 方式压入场景 '{}'（不阻断下层）", scene->Name());
    m_Stack.push_back(MakeEntry(std::move(scene)));
}

bool SceneManager::Remove(Scene* scene) {
    if (scene == nullptr) {
        return false;
    }
    for (auto it = m_Stack.begin(); it != m_Stack.end(); ++it) {
        if ((*it)->scene.get() == scene) {
            // 先取名字再 erase：erase 会析构 Entry（连带场景），之后再解引用是 UAF。
            const std::string name = scene->Name();
            m_Stack.erase(it);
            GS_LOG_INFO("SceneManager: 已卸载场景 '{}'", name);
            return true;
        }
    }
    GS_LOG_WARN("SceneManager::Remove: 未找到目标场景（可能不属于本管理器）");
    return false;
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
    return m_Stack.empty() ? nullptr : m_Stack.back()->scene.get();
}

const Scene* SceneManager::Top() const noexcept {
    return m_Stack.empty() ? nullptr : m_Stack.back()->scene.get();
}

Scene* SceneManager::At(usize depthFromBottom) noexcept {
    return (depthFromBottom < m_Stack.size()) ? m_Stack[depthFromBottom]->scene.get()
                                              : nullptr;
}

// ---- 驱动 ----

void SceneManager::Update(float deltaSeconds) {
    AdvanceTransition(deltaSeconds);

    // 从栈顶往下：更新到第一个 blocksUpdate=true 的场景为止（含它自己）。
    // 菜单在上、野外在下：更新菜单 → 它 blocksUpdate → 停，野外因此暂停。
    for (auto it = m_Stack.rbegin(); it != m_Stack.rend(); ++it) {
        (*it)->scene->Update(deltaSeconds);
        if ((*it)->scene->blocksUpdate) {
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
        if (m_Stack[i - 1]->scene->blocksRender) {
            start = i - 1;
            break;
        }
    }
    // 场景栈只持有 2D 绘制能力（多场景淡入淡出属于 2D 游戏宿主）；MeshDrawItem 在此忽略。
    SpriteBatchSceneVisitor visitor(renderer);
    for (usize i = start; i < m_Stack.size(); ++i) {
        m_Stack[i]->scene->CollectDrawables(visitor);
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
    // 先为新场景创建 Entry（含物理世界），再销毁旧栈顶：进程级后端与过渡都更平滑。
    std::unique_ptr<Entry> next = MakeEntry(std::move(m_PendingScene));
    m_PendingScene.reset();
    if (!m_Stack.empty()) {
        m_Stack.pop_back(); // 旧场景在这里析构：物理世界与实体全量释放
    }
    m_Stack.push_back(std::move(next));
}

} // namespace gs

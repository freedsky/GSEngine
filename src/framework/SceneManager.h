#pragma once

#include <memory>
#include <vector>

#include "core/Time.h"
#include "core/Types.h"
#include "framework/Scene.h"

namespace gs {

class IRenderer2D;

// 场景切换的过渡阶段。Replace 走 FadeOut → (换场景) → FadeIn 三步，
// 中间没有"直接跳"的分支——黑幕到全黑那一刻才是新旧场景的唯一交接点。
enum class SceneTransition {
    None,
    FadeOut,
    FadeIn,
};

// ---- SceneManager -----------------------------------------------------------
// 场景栈："当前该谁更新、该谁渲染"变成一个循环，而不是 `if (inBattle)` 式的
// 布尔传染——后者会让每个函数都长出一个状态参数。
//
// 栈的语义（与 M4 计划一致）：
//   - Update：从栈顶往下，遇到 blocksUpdate=true 的场景更新完就停——
//     菜单（blocksUpdate=true、blocksRender=false）会暂停底下的野外场景，
//     但自己仍然可见地画在上面；
//   - Render：从"从上往下第一个 blocksRender=true 的场景"开始画到栈顶。
//     菜单 blocksRender=false 时这一条保证底下那层仍然被画出来。
//
// 过渡：Replace 淡出 2×FadeSeconds 秒的总时长（默认 0.125×2 = 0.25 秒，
// 对齐验收标准）。过渡期间 IsTransitioning() 为 true，游戏层应据此忽略输入。
class SceneManager {
public:
    SceneManager();
    ~SceneManager();

    SceneManager(const SceneManager&) = delete;
    SceneManager& operator=(const SceneManager&) = delete;

    // ---- 栈操作 ----

    // 压入新场景（成为新的栈顶）。nullptr 被忽略。
    void Push(std::unique_ptr<Scene> scene);

    // T2-C：以 additive（叠加）方式压入——该场景参与更新/渲染但不阻断下层
    // （把 blocksUpdate/blocksRender 置 false）。用于流式追加场景、HUD/覆盖场景。
    void PushAdditive(std::unique_ptr<Scene> scene);

    // T2-C：卸载指定场景（从栈中移除，触发物理摘除与场景析构）。不在栈中返回 false。
    bool Remove(Scene* scene);

    // 弹出栈顶。空栈时是空操作。
    void Pop();

    // 替换栈顶：淡出 → 销毁旧栈顶 → 装入新场景 → 淡入。
    // 过渡进行中再调用会被忽略并告警（排队换场景会让状态机有重入风险）。
    void Replace(std::unique_ptr<Scene> scene);

    // ---- 查询 ----

    [[nodiscard]] Scene* Top() noexcept;
    [[nodiscard]] const Scene* Top() const noexcept;

    // 从栈底数第 depth 层（0 = 栈底）。越界返回 nullptr。
    [[nodiscard]] Scene* At(usize depthFromBottom) noexcept;

    [[nodiscard]] usize Depth() const noexcept { return m_Stack.size(); }

    [[nodiscard]] bool IsTransitioning() const noexcept {
        return m_Transition != SceneTransition::None;
    }

    [[nodiscard]] SceneTransition Transition() const noexcept { return m_Transition; }

    // 当前黑幕透明度 0..1（淡出时升、淡入时降）。渲染内部使用，也方便调试。
    [[nodiscard]] float FadeAlpha() const noexcept { return m_FadeAlpha; }

    // ---- 驱动 ----

    void Update(float deltaSeconds);

    // 提交可见场景 + 过渡黑幕。viewSize 是虚拟分辨率（黑幕要盖满整屏）。
    void Render(IRenderer2D& renderer, Extent2D viewSize);

    // ---- 拆开版（给"有 UI 覆盖层"的层用） ----
    //
    // 场景精灵在世界相机下画、HUD/菜单在**另一个相机**（屏幕坐标）下画，
    // 两者天然是两个批次；跨批次只能靠提交顺序决定上下。若黑幕跟场景一起
    // 在第一批提交，第二批的 UI 就会盖在黑幕上——过渡时"画面黑了、HUD 还亮着"。
    //
    // 所以有 UI 的层应该这样组织：
    //   BeginScene(世界相机); RenderScenes(r);              EndScene();
    //   BeginScene(HUD 相机);  画 UI; RenderFade(r, view);  EndScene();
    // 黑幕永远最后提交，UI 与场景都被它盖住。
    void RenderScenes(IRenderer2D& renderer);
    void RenderFade(IRenderer2D& renderer, Extent2D viewSize);

    // ---- 可调参数 ----

    // 单侧淡入/淡出时长（秒）。总时长 = 2×。
    float FadeSeconds = 0.125f;

    // M9.7：场景挂接物理开关（默认 true；Push 入栈时生效，已入栈场景不受影响）。
    void SetPhysicsEnabled(bool enabled) noexcept { m_PhysicsEnabled = enabled; }
    [[nodiscard]] bool IsPhysicsEnabled() const noexcept { return m_PhysicsEnabled; }

    // 场景挂接物理的固定步长配置（Push 入栈时生效；非法值忽略并保持原配置）。
    void SetPhysicsFixedStep(float fixedDt, int maxSubSteps) noexcept;

    // T1-A：从唯一权威时间配置派生物理固定步（组合根在创建 SceneManager 后调用一次）。
    // 仅依赖 core::TimeSettings，不依赖 app::EngineContext（保持分层的单向依赖）。
    void ConfigureTime(const TimeSettings& settings);
    [[nodiscard]] float PhysicsFixedDt() const noexcept { return m_PhysicsFixedDt; }
    [[nodiscard]] int PhysicsMaxSubSteps() const noexcept { return m_PhysicsMaxSubSteps; }

private:
    struct Entry;
    std::unique_ptr<Entry> MakeEntry(std::unique_ptr<Scene> scene);
    void AdvanceTransition(float deltaSeconds);
    void ApplyPendingReplace();

    // Entry 拥有 Scene 与随场景挂接的 2D/3D 物理世界、系统与角色桥接。
    // 声明为 unique_ptr<Entry>：Entry 定义在 .cpp，头文件不暴露物理后端依赖。
    std::vector<std::unique_ptr<Entry>> m_Stack;

    // Replace 期间暂存"接下来要上的场景"——淡出结束前它不参与任何更新/渲染。
    std::unique_ptr<Scene> m_PendingScene;

    SceneTransition m_Transition = SceneTransition::None;
    float m_TransitionTime = 0.0f;
    float m_FadeAlpha = 0.0f;
    bool m_PhysicsEnabled = true;
    float m_PhysicsFixedDt = 1.0f / 60.0f;
    int m_PhysicsMaxSubSteps = 5;
    bool m_BackendRetained = false;
};

} // namespace gs

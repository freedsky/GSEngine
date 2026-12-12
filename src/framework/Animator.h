#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "framework/Component.h"

namespace eva {

class TextureAtlas;

// ---- Animator ---------------------------------------------------------------
// 帧动画：按 fps 推进帧名列表，每换一帧就把图集里对应帧的 UV 写到
// 同实体的 SpriteRenderer 上。
//
// 关键约定：
//   1. **只改 UV，不碰纹理**——换帧是"同一张图集换个区域"，不是换图。
//      这也是为什么动画必须走图集：每帧一张独立纹理的话，合批立刻失效；
//   2. **按 dt 累加，不按帧计数**——120Hz 与 60Hz 显示器上同一段动画的
//      时长相同。按"每次 Update 前进一帧"写出来的动画在 144Hz 屏上会快一倍；
//   3. 片段由代码注册（AddClip），组件序列化只存"当前播哪个"的名字——
//      片段内容是数据（帧名列表），状态是引用（片段名）。
class Animator final : public Component {
public:
    // 一个动画片段。
    struct Clip {
        std::string name;
        std::vector<std::string> frames; // 图集帧名，如 "hero_0"
        float fps = 8.0f;
        bool loop = true;

        // 事件帧：进入这一帧时触发一次 onEventFrame（脚步声、攻击判定）。
        // -1 表示没有事件帧。
        int eventFrame = -1;
    };

    [[nodiscard]] std::string_view TypeName() const noexcept override { return "Animator"; }

    // ---- 片段 ----

    // 注册片段（同名覆盖）。片段可以随时注册，必须在 Play 之前/或者后补注册都可。
    void AddClip(Clip clip);
    [[nodiscard]] bool HasClip(std::string_view clipName) const;

    // 播放。片段不存在时告警并返回 false（当前动画不受影响）。
    // 重复播放同一个片段会**从头开始**（连击动作重播是正常需求）。
    bool Play(std::string_view clipName);

    // 停止并停在当前帧（不清 UV：画面保持最后一帧，避免闪一下整图）。
    void Stop();

    [[nodiscard]] bool IsPlaying() const noexcept { return m_Playing; }
    [[nodiscard]] std::string_view CurrentClipName() const noexcept;
    [[nodiscard]] int CurrentFrame() const noexcept { return m_FrameIndex; }

    // ---- 每帧驱动 ----

    // 推进时间 → 计算帧索引 → 换帧时更新 SpriteRenderer.uv → 触发事件帧。
    // 没有 SpriteRenderer 的实体上也能跑（只推进时间，不写 UV）。
    void Update(Entity& owner, float deltaSeconds) override;

    // ---- 外部依赖与回调 ----

    // 帧名 → UV 的解析表。不持有（图集归场景/资源层所有）。
    // 为空时动画仍然推进帧索引，但不会改 UV（可用于纯逻辑动画）。
    const TextureAtlas* atlas = nullptr;

    // 进入 Clip::eventFrame 时调用一次（每次播放每个事件帧只触发一次）。
    std::function<void()> onEventFrame;

    // ---- 序列化：只存状态，不存片段内容 ----
    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;

private:
    std::unordered_map<std::string, Clip> m_Clips;
    const Clip* m_CurrentClip = nullptr; // 指向 m_Clips 里的元素，注册新片段不失效
    float m_Time = 0.0f;
    int m_FrameIndex = -1;
    bool m_Playing = false;
    // 事件帧只在"刚进入该帧"的那一次触发，用这个标记避免重复。
    bool m_EventFired = false;

    // FromJson 读到片段名但片段还没注册时暂存；Update 发现片段就绪后自动 Play。
    std::string m_PendingClipName;
};

} // namespace eva

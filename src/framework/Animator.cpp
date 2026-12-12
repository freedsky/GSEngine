#include "framework/Animator.h"

#include "assets/TextureAtlas.h"
#include "core/Log.h"
#include "framework/Components.h"
#include "framework/Entity.h"

namespace eva {

// ---- 片段 ----

void Animator::AddClip(Clip clip) {
    // unordered_map 的节点稳定：注册新片段不会搬移已有元素，
    // m_CurrentClip 指针（若有）继续有效。这是选 map 而不是 vector 的理由之一。
    const std::string name = clip.name;
    m_Clips[name] = std::move(clip);
}

bool Animator::HasClip(std::string_view clipName) const {
    return m_Clips.find(std::string(clipName)) != m_Clips.end();
}

bool Animator::Play(std::string_view clipName) {
    const auto it = m_Clips.find(std::string(clipName));
    if (it == m_Clips.end()) {
        EVA_LOG_WARN("Animator: 片段不存在 '{}'", clipName);
        return false;
    }

    m_CurrentClip = &it->second;
    m_Time = 0.0f;
    m_FrameIndex = -1; // 强制下一次 Update 写第一帧的 UV
    m_Playing = true;
    m_EventFired = false;
    return true;
}

void Animator::Stop() {
    // 只停推进，不清 UV：画面保持当前帧，避免闪一下整图。
    m_Playing = false;
}

std::string_view Animator::CurrentClipName() const noexcept {
    return (m_CurrentClip != nullptr) ? std::string_view(m_CurrentClip->name) : std::string_view{};
}

// ---- 每帧驱动 ----

void Animator::Update(Entity& owner, float deltaSeconds) {
    // 读档时片段可能还没注册（注册是代码行为，加载是数据行为）。
    // 这里每帧尝试补播一次，注册完成后自动接上。
    if (!m_Playing && !m_PendingClipName.empty() && Play(m_PendingClipName)) {
        m_PendingClipName.clear();
    }

    if (m_CurrentClip == nullptr || m_CurrentClip->frames.empty() ||
        m_CurrentClip->fps <= 0.0f) {
        return;
    }
    // 已停止且已经写过帧（非循环播完）：不再推进，保持最后一帧。
    if (!m_Playing && m_FrameIndex >= 0) {
        return;
    }

    const Clip& clip = *m_CurrentClip;
    m_Time += deltaSeconds;

    const int frameCount = static_cast<int>(clip.frames.size());
    int frameIndex = static_cast<int>(m_Time * clip.fps); // dt 累加 → 帧号
    if (clip.loop) {
        frameIndex %= frameCount;
    } else if (frameIndex >= frameCount) {
        frameIndex = frameCount - 1;
        m_Playing = false; // 非循环：播完停住，不回到第 0 帧
    }

    // 事件帧：刚进入时触发一次；离开后重置标记，下一圈再进入会重新触发。
    if (clip.eventFrame >= 0) {
        if (frameIndex == clip.eventFrame) {
            if (!m_EventFired) {
                m_EventFired = true;
                if (onEventFrame) {
                    onEventFrame();
                }
            }
        } else {
            m_EventFired = false;
        }
    }

    // 换帧才写 UV：同一帧上反复写没有意义，还会白白弄脏 SpriteRenderer。
    if (frameIndex != m_FrameIndex) {
        m_FrameIndex = frameIndex;

        if (atlas != nullptr) {
            if (const AtlasFrame* frame = atlas->Get(clip.frames[static_cast<usize>(frameIndex)])) {
                if (SpriteRenderer* sprite = owner.Get<SpriteRenderer>()) {
                    sprite->uv = frame->uv;
                }
            }
        }
    }
}

// ---- 序列化 ----

void Animator::ToJson(nlohmann::json& out) const {
    // 只存"当前播哪个"。fps/loop/帧列表属于片段内容，由代码注册——
    // 存两份迟早不一致（改了片段定义忘了改存档）。计划格式里的
    // "fps"/"loop" 字段据此省略。
    out["clip"] = (m_CurrentClip != nullptr) ? m_CurrentClip->name : std::string();
}

bool Animator::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    const auto it = in.find("clip");
    if (it == in.end() || !it->is_string()) {
        return true; // 没写 clip 就是"不播"，合法
    }

    const std::string clipName = it->get<std::string>();
    if (clipName.empty()) {
        return true;
    }
    if (!Play(clipName)) {
        // 片段尚未注册：暂存，Update 里补播。
        m_PendingClipName = clipName;
    }
    return true;
}

} // namespace eva

#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

#include <glm/glm.hpp>

#include "platform/Input.h"

namespace eva {

// IInput 的实现：状态完全由事件驱动，不直接向 SDL 查询键盘/鼠标。
//
// 为什么名字带 SDL 却不 include SDL？
//   - 所有状态都来自 SDLWindow 翻译后的 *Event；
//   - 这一层只维护"按下 / 本帧按下 / 本帧抬起"三张表 + 鼠标与文本缓冲。
// 好处：输入逻辑可以脱离窗口做单元测试（喂事件即可）——
// M3.7 的 InputAction 用例就靠这一点。
class SDLInput final : public IInput {
public:
    SDLInput() = default;

    SDLInput(const SDLInput&) = delete;
    SDLInput& operator=(const SDLInput&) = delete;

    void NewFrame() override;
    void OnEvent(const Event& event) override;
    void SetEnabled(bool enabled) override;

    [[nodiscard]] bool IsKeyDown(Key key) const override;
    [[nodiscard]] bool WasKeyPressed(Key key) const override;
    [[nodiscard]] bool WasKeyReleased(Key key) const override;
    [[nodiscard]] bool AnyKeyDown() const override;

    [[nodiscard]] glm::vec2 MousePosition() const override;
    [[nodiscard]] glm::vec2 MouseDelta() const override;
    [[nodiscard]] bool IsMouseButtonDown(MouseButton button) const override;
    [[nodiscard]] bool WasMouseButtonPressed(MouseButton button) const override;
    [[nodiscard]] bool WasMouseButtonReleased(MouseButton button) const override;
    [[nodiscard]] glm::vec2 ScrollDelta() const override;

    [[nodiscard]] std::string_view TextThisFrame() const override;

private:
    // Key 的取值目前都小于 100，256 足够覆盖且留有余量。
    // 用固定数组而不是 unordered_set：O(1) 访问、零分配、对缓存友好。
    static constexpr std::size_t kKeySlots = 256;

    // MouseButton 只有 5 个有效值（Left/Middle/Right/X1/X2），
    // 取 8 是为了让索引计算有余量、且 8 字节能塞进一个机器字做位运算优化。
    static constexpr std::size_t kMouseSlots = 8;

    // 越界检查写成 constexpr 成员函数：Key/MouseButton 都可能拿到 Unknown，
    // 而 MouseButton::Unknown = -1，转成 size_t 是个天文数字，必须挡住。
    [[nodiscard]] static constexpr bool IsValidKey(Key key) noexcept {
        return static_cast<std::size_t>(key) < kKeySlots;
    }

    [[nodiscard]] static constexpr bool IsValidButton(MouseButton button) noexcept {
        return static_cast<std::size_t>(button) < kMouseSlots;
    }

    // ---- 键盘：电平 + 两个边沿 ----
    std::array<bool, kKeySlots> m_Down{};      // 电平：当前是否按住
    std::array<bool, kKeySlots> m_Pressed{};   // 边沿：本帧刚按下
    std::array<bool, kKeySlots> m_Released{};  // 边沿：本帧刚抬起

    // ---- 鼠标 ----
    std::array<bool, kMouseSlots> m_MouseDown{};
    std::array<bool, kMouseSlots> m_MousePressed{};
    std::array<bool, kMouseSlots> m_MouseReleased{};

    // 位置是绝对坐标（跨帧保留），Delta 是增量（每帧归零）。
    // 为什么不留 SDL 的 xrel/yrel：窗口可能被移动/缩放，绝对坐标更可靠，
    // 增量由"本次位置 - 上次位置"算出来，顺便自动处理了事件合并。
    glm::vec2 m_MousePos{0.0f};
    glm::vec2 m_MouseDelta{0.0f};

    // 是否收到过第一次鼠标移动。
    // 首帧不产生 delta：鼠标静止时 SDL 不发 motion 事件，m_MousePos 停在 (0,0)，
    // 若直接参与减法会算出一个"从左上角瞬移到当前位置"的假增量。
    bool m_HasMousePos = false;

    glm::vec2 m_ScrollDelta{0.0f};

    // 本帧的文本（多次 TextInput 事件拼接）。
    // 用 string 而不是 vector<char>：要和 TextInputEvent 的 UTF-8 直接拼接。
    std::string m_Text;

    // 关闭时 OnEvent 整体跳过：状态保持清零后的样子，查询一律返回 false。
    bool m_Enabled = true;
};

} // namespace eva

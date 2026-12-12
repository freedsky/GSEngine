#include "foundation/InputAction.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "core/Log.h"
#include "platform/Input.h"

namespace eva {
namespace {

using Json = nlohmann::json;

// ---------------------------------------------------------------------------
// 键名 → Key
// ---------------------------------------------------------------------------
// 加载时查一次，用线性查找完全够（70 项，只在 LoadFromJson 里跑）。
// 不建 unordered_map：初始化顺序、哈希函数、内存都是额外的复杂度，
// 换来的"快 1 微秒"在这一层没有任何意义。

struct KeyNameEntry {
    std::string_view name;
    Key key;
};

// 名字必须和 InputAction.h 注释里承诺的那份清单一致。
// 新增键位时两处一起改——不一致的症状是"绑定表里写了但解析成 Unknown"，
// 日志里会明确指出是哪个名字不认识，所以不会静默失败。
constexpr KeyNameEntry kKeyNames[] = {
    {"A", Key::A}, {"B", Key::B}, {"C", Key::C}, {"D", Key::D},
    {"E", Key::E}, {"F", Key::F}, {"G", Key::G}, {"H", Key::H},
    {"I", Key::I}, {"J", Key::J}, {"K", Key::K}, {"L", Key::L},
    {"M", Key::M}, {"N", Key::N}, {"O", Key::O}, {"P", Key::P},
    {"Q", Key::Q}, {"R", Key::R}, {"S", Key::S}, {"T", Key::T},
    {"U", Key::U}, {"V", Key::V}, {"W", Key::W}, {"X", Key::X},
    {"Y", Key::Y}, {"Z", Key::Z},

    // 数字行用 "0"–"9"，不是 "Num0"：写绑定表的人自然会写 "1"。
    {"0", Key::Num0}, {"1", Key::Num1}, {"2", Key::Num2}, {"3", Key::Num3},
    {"4", Key::Num4}, {"5", Key::Num5}, {"6", Key::Num6}, {"7", Key::Num7},
    {"8", Key::Num8}, {"9", Key::Num9},

    {"F1", Key::F1}, {"F2", Key::F2}, {"F3", Key::F3}, {"F4", Key::F4},
    {"F5", Key::F5}, {"F6", Key::F6}, {"F7", Key::F7}, {"F8", Key::F8},
    {"F9", Key::F9}, {"F10", Key::F10}, {"F11", Key::F11}, {"F12", Key::F12},

    {"Up", Key::Up}, {"Down", Key::Down}, {"Left", Key::Left}, {"Right", Key::Right},

    {"Space", Key::Space}, {"Enter", Key::Enter}, {"Escape", Key::Escape},
    {"Tab", Key::Tab}, {"Backspace", Key::Backspace}, {"Delete", Key::Delete},
    {"Insert", Key::Insert}, {"Home", Key::Home}, {"End", Key::End},
    {"PageUp", Key::PageUp}, {"PageDown", Key::PageDown},

    {"LeftShift", Key::LeftShift}, {"LeftControl", Key::LeftControl},
    {"LeftAlt", Key::LeftAlt}, {"RightShift", Key::RightShift},
    {"RightControl", Key::RightControl}, {"RightAlt", Key::RightAlt},
};

Key KeyFromName(std::string_view name) noexcept {
    for (const KeyNameEntry& entry : kKeyNames) {
        if (entry.name == name) {
            return entry.key;
        }
    }
    return Key::Unknown;
}

MouseButton MouseButtonFromName(std::string_view name) noexcept {
    if (name == "Left")   { return MouseButton::Left; }
    if (name == "Middle") { return MouseButton::Middle; }
    if (name == "Right")  { return MouseButton::Right; }
    if (name == "X1")     { return MouseButton::X1; }
    if (name == "X2")     { return MouseButton::X2; }
    return MouseButton::Unknown;
}

// ---------------------------------------------------------------------------
// 单个动作的解析
// ---------------------------------------------------------------------------
// 返回 false 表示这个动作整体不可用（不是对象、或两个字段都缺）。
// 单个键名不认识只跳过那个键，不影响同一动作的其它键——
// 否则手写绑定表时打错一个字母，整个 Confirm 就废了。
bool ParseBinding(const Json& node, ActionBinding& out) {
    if (!node.is_object()) {
        return false;
    }

    if (const auto it = node.find("keys"); it != node.end() && it->is_array()) {
        for (const Json& value : *it) {
            if (!value.is_string()) {
                continue;
            }
            const std::string name = value.get<std::string>();
            const Key key = KeyFromName(name);
            if (key == Key::Unknown) {
                EVA_LOG_WARN("绑定表: 不认识的键名 \"{}\"（已跳过）", name);
                continue;
            }
            out.keys.push_back(key);
        }
    }

    if (const auto it = node.find("mouse"); it != node.end() && it->is_array()) {
        for (const Json& value : *it) {
            if (!value.is_string()) {
                continue;
            }
            const std::string name = value.get<std::string>();
            const MouseButton button = MouseButtonFromName(name);
            if (button == MouseButton::Unknown) {
                EVA_LOG_WARN("绑定表: 不认识的鼠标键 \"{}\"（已跳过）", name);
                continue;
            }
            out.mouseButtons.push_back(button);
        }
    }

    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// InputActionMap
// ---------------------------------------------------------------------------

bool InputActionMap::LoadFromJson(std::string_view json) {
    // 关掉异常：本工程从 FileSystem 开始就用返回值表达失败。
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded()) {
        EVA_LOG_ERROR("动作表: JSON 语法错误");
        return false;
    }
    if (!root.is_object()) {
        EVA_LOG_ERROR("动作表: 根节点不是对象");
        return false;
    }

    const auto actionsIt = root.find("actions");
    if (actionsIt == root.end() || !actionsIt->is_object()) {
        EVA_LOG_ERROR("动作表: 缺少 \"actions\" 对象");
        return false;
    }

    // 重新加载时先清空：否则旧动作会和新动作混在一起，
    // 表现为"改了 JSON 但旧绑定还在生效"。
    m_Actions.clear();
    m_WarnedMissing.clear();

    std::size_t skipped = 0;
    for (const auto& [name, value] : actionsIt->items()) {
        ActionBinding binding;
        if (!ParseBinding(value, binding)) {
            EVA_LOG_WARN("动作表: \"{}\" 不是对象（已跳过）", name);
            ++skipped;
            continue;
        }
        if (binding.Empty()) {
            // 空绑定是个几乎肯定写错了的动作：定义了一个永远不触发的意图。
            // 与其让它静默存在、将来在游戏逻辑里查不出问题，不如这里就报出来。
            EVA_LOG_WARN("动作表: \"{}\" 没有任何有效绑定（已跳过）", name);
            ++skipped;
            continue;
        }

        Entry entry;
        entry.binding = std::move(binding);
        m_Actions.emplace(name, std::move(entry));
    }

    if (m_Actions.empty()) {
        EVA_LOG_ERROR("动作表: 没有任何有效动作");
        return false;
    }

    EVA_LOG_INFO("动作表已加载: {} 个动作（跳过 {} 个）", m_Actions.size(), skipped);
    return true;
}

void InputActionMap::Update(const IInput& input) {
    for (auto& pair : m_Actions) {
        Entry& entry = pair.second;

        // ---- 第一步：把所有来源聚合成一个电平 ----
        //
        // 为什么不用 input.WasKeyPressed() 直接算边沿：
        // Confirm 可能绑了「空格 + 回车」。玩家按住空格（Confirm 已按下），
        // 再按一下回车——WasKeyPressed(Enter) 为真，但动作从未松开过，
        // 不该再触发一次。用聚合电平算边沿，这个情况自然就不成立。
        bool anyDown = false;

        for (const Key key : entry.binding.keys) {
            if (input.IsKeyDown(key)) {
                anyDown = true;
                break;
            }
        }
        if (!anyDown) {
            for (const MouseButton button : entry.binding.mouseButtons) {
                if (input.IsMouseButtonDown(button)) {
                    anyDown = true;
                    break;
                }
            }
        }

        // ---- 第二步：由电平算边沿 ----
        // 顺序不能反：pressed/released 都要用"上一帧的 down"，
        // 先更新 down 就永远算不出边沿。
        entry.state.pressed  = anyDown && !entry.state.down;
        entry.state.released = !anyDown && entry.state.down;
        entry.state.down     = anyDown;
    }
}

const InputActionMap::Entry* InputActionMap::Find(std::string_view action) const {
    // unordered_map<std::string, Entry> 的 find 需要一个 std::string。
    // C++20 的异构查找要求自定义 hash 提供 is_transparent，
    // 为几十次/帧的查询引一套模板机制不值得；而动作名都很短（<16 字符），
    // 构造的临时 string 走 SSO，不碰堆。
    const auto it = m_Actions.find(std::string(action));
    return it == m_Actions.end() ? nullptr : &it->second;
}

void InputActionMap::WarnMissingOnce(std::string_view action) const {
    // insert().second 为 true 表示第一次插入，也就是第一次遇到这个名字。
    // 用名字作 key（而不是一个布尔标志）：拼错三个不同的动作名，各提醒一次。
    if (m_WarnedMissing.insert(std::string(action)).second) {
        EVA_LOG_WARN("动作表: 不存在 \"{}\"（拼写错误？）", action);
    }
}

bool InputActionMap::IsDown(std::string_view action) const {
    const Entry* entry = Find(action);
    if (entry == nullptr) {
        WarnMissingOnce(action);
        return false;
    }
    return entry->state.down;
}

bool InputActionMap::WasPressed(std::string_view action) const {
    const Entry* entry = Find(action);
    if (entry == nullptr) {
        WarnMissingOnce(action);
        return false;
    }
    return entry->state.pressed;
}

bool InputActionMap::WasReleased(std::string_view action) const {
    const Entry* entry = Find(action);
    if (entry == nullptr) {
        WarnMissingOnce(action);
        return false;
    }
    return entry->state.released;
}

bool InputActionMap::HasAction(std::string_view action) const {
    // 不警告：这个函数的用途正是"先问有没有，再决定用不用"。
    return Find(action) != nullptr;
}

const ActionBinding* InputActionMap::GetBinding(std::string_view action) const {
    const Entry* entry = Find(action);
    return entry == nullptr ? nullptr : &entry->binding;
}

void InputActionMap::Clear() {
    m_Actions.clear();
    m_WarnedMissing.clear();
}

} // namespace eva

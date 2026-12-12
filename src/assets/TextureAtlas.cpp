#include "assets/TextureAtlas.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <unordered_set>
#include <utility>

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "platform/FileSystem.h"

namespace eva {
namespace {

using Json = nlohmann::json;

// 与 ResourceManager 里同名的判断重复了一次（第二次出现）。
// 按项目的"三次再抽象"规则先放着；第三次出现时抽到 platform/PathUtil.h。
bool IsAbsolutePath(std::string_view path) noexcept {
    if (path.empty()) {
        return false;
    }
    if (path.front() == '/') {
        return true;
    }
    return path.size() >= 2 && path[1] == ':';
}

// 从 JSON 里取数字，类型不对或缺失时用 fallback。
// 不用 node["x"].get<double>()：类型不符会抛异常，而本工程约定不使用异常。
double NumberOr(const Json& node, const char* key, double fallback) {
    const auto it = node.find(key);
    if (it == node.end() || !it->is_number()) {
        return fallback;
    }
    return it->get<double>();
}

// 帧矩形（像素）。x/y/w/h 全部按 double 取，最后再判断合法性，
// 避免"先转 int 再判断"导致 0.9 悄悄变成 0。
struct FrameRect {
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
};

} // namespace

std::optional<TextureAtlas> TextureAtlas::LoadFromJson(std::string_view jsonText,
                                                       Extent2D atlasSize) {
    if (atlasSize.width <= 0 || atlasSize.height <= 0) {
        EVA_LOG_ERROR("TextureAtlas: 图集尺寸非法 ({}x{})", atlasSize.width,
                      atlasSize.height);
        return std::nullopt;
    }

    // allow_exceptions = false：语法错误时返回 discarded 值，不抛异常。
    const std::string text(jsonText);
    const Json root = Json::parse(text, nullptr, false);
    if (root.is_discarded()) {
        EVA_LOG_ERROR("TextureAtlas: JSON 语法错误");
        return std::nullopt;
    }

    const auto framesIt = root.find("frames");
    if (framesIt == root.end()) {
        EVA_LOG_ERROR("TextureAtlas: 缺少 \"frames\" 字段");
        return std::nullopt;
    }

    TextureAtlas atlas;
    const double atlasW = static_cast<double>(atlasSize.width);
    const double atlasH = static_cast<double>(atlasSize.height);
    std::size_t invalidFrames = 0;

    // 把一帧写进表。非法帧不中断整个加载：一张图集里有 200 帧，
    // 因为一个拼错的条目就全盘失败，排查成本远高于"跳过它并记一条日志"。
    const auto addFrame = [&](const std::string& name, const Json& node) {
        const auto frameIt = node.find("frame");
        if (frameIt == node.end() || !frameIt->is_object()) {
            ++invalidFrames;
            EVA_LOG_WARN("TextureAtlas: 帧 \"{}\" 缺少 frame 对象", name);
            return;
        }

        FrameRect rect;
        rect.x = NumberOr(*frameIt, "x", 0.0);
        rect.y = NumberOr(*frameIt, "y", 0.0);
        rect.w = NumberOr(*frameIt, "w", 0.0);
        rect.h = NumberOr(*frameIt, "h", 0.0);

        if (!(rect.w > 0.0) || !(rect.h > 0.0)) {
            ++invalidFrames;
            EVA_LOG_WARN("TextureAtlas: 帧 \"{}\" 尺寸非法 ({}x{})", name, rect.w,
                         rect.h);
            return;
        }

        // 越界检查：像素图集是精确的，x+w 超过宽度说明 JSON 与图片不匹配。
        // 这里不做 clamp——被悄悄截断的 UV 会表现为"精灵边缘缺一条"，极难定位。
        if (rect.x < 0.0 || rect.y < 0.0 || rect.x + rect.w > atlasW ||
            rect.y + rect.h > atlasH) {
            ++invalidFrames;
            EVA_LOG_WARN("TextureAtlas: 帧 \"{}\" 超出图集范围 ({}x{} @ {}x{})", name,
                         rect.w, rect.h, atlasW, atlasH);
            return;
        }

        AtlasFrame frame;
        frame.uv = Rect{static_cast<float>(rect.x / atlasW),
                        static_cast<float>(rect.y / atlasH),
                        static_cast<float>(rect.w / atlasW),
                        static_cast<float>(rect.h / atlasH)};
        frame.size = Extent2D{static_cast<int>(rect.w), static_cast<int>(rect.h)};

        if (!atlas.m_Frames.emplace(name, frame).second) {
            // 重名：保留先出现的那个，后面的忽略。
            EVA_LOG_WARN("TextureAtlas: 帧名重复 \"{}\"，忽略后者", name);
        }
    };

    if (framesIt->is_object()) {
        // Aseprite "JSON (Hash)"：{ "frames": { "name": { "frame": {...} } } }
        for (const auto& [name, node] : framesIt->items()) {
            addFrame(name, node);
        }
    } else if (framesIt->is_array()) {
        // Aseprite "JSON (Array)"：[ { "filename": "name", "frame": {...} } ]
        for (const Json& item : *framesIt) {
            const auto nameIt = item.find("filename");
            if (nameIt == item.end() || !nameIt->is_string()) {
                ++invalidFrames;
                EVA_LOG_WARN("TextureAtlas: 数组格式的帧缺少 filename");
                continue;
            }
            addFrame(nameIt->get<std::string>(), item);
        }
    } else {
        EVA_LOG_ERROR("TextureAtlas: \"frames\" 既不是对象也不是数组");
        return std::nullopt;
    }

    if (atlas.m_Frames.empty()) {
        EVA_LOG_ERROR("TextureAtlas: 没有任何有效帧（跳过 {} 个非法条目）",
                      invalidFrames);
        return std::nullopt;
    }

    EVA_LOG_INFO("图集已解析: {} 帧（跳过 {} 个非法条目，图集 {}x{}）",
                 atlas.m_Frames.size(), invalidFrames, atlasSize.width,
                 atlasSize.height);
    return atlas;
}

std::optional<TextureAtlas> TextureAtlas::LoadFromFile(std::string_view path,
                                                       Extent2D atlasSize) {
    const std::string resolved =
        IsAbsolutePath(path) ? std::string(path) : AssetPaths::PathOf(path);
    if (resolved.empty()) {
        EVA_LOG_ERROR("TextureAtlas: 资源根不可用，无法加载 {}", path);
        return std::nullopt;
    }

    const auto text = FileSystem::ReadText(resolved);
    if (!text) {
        return std::nullopt;   // ReadText 已记录路径与失败原因
    }

    return LoadFromJson(*text, atlasSize);
}

const AtlasFrame* TextureAtlas::Get(std::string_view name) const {
    const std::string key(name);
    if (const auto it = m_Frames.find(key); it != m_Frames.end()) {
        return &it->second;
    }

    // 拼错帧名会表现为"精灵完全不显示"，而画面里可能有一万个正常的精灵，
    // 不报错的话根本无从下手。同名只报一次，避免每帧刷屏。
    static std::unordered_set<std::string> warned;
    if (warned.emplace(key).second) {
        EVA_LOG_WARN("TextureAtlas: 不存在的帧 \"{}\"", key);
    }
    return nullptr;
}

bool TextureAtlas::Contains(std::string_view name) const {
    return m_Frames.find(std::string(name)) != m_Frames.end();
}

} // namespace eva

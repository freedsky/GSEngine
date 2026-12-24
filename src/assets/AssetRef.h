#pragma once

#include <string>

namespace gs {

// ---- AssetRef（T1-B+）-------------------------------------------------------
// 稳定资源引用：优先用 GUID（id），无 id 时回退到路径（兼容旧存档 / 未登记资产）。
// 组件的运行时以路径为主（texturePath/fontPath/...），本结构用于把稳定标识（guid）
// 一并存档/解析，避免"改路径即断引用"，同时保持与旧存档的双向兼容。
struct AssetRef {
    std::string id;   // "guid:xxxxxxxx" 或空
    std::string path; // 回退路径（相对资源根或绝对）

    [[nodiscard]] bool Empty() const noexcept { return id.empty() && path.empty(); }
};

} // namespace gs

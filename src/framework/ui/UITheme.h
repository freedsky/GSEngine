#pragma once

// UI 主题：图集布局 + 9-slice 边距 + 调色板 + 字体度量。全是编译期常量。
//
// ============================================================================
// 为什么是常量，而不是计划 F6-33 写的"从 JSON 加载"
// ============================================================================
//
// 一套主题、一张图集，值是死的。换 JSON 唯一的收益是"改配色不用重编译"，
// 代价是给 UI 增加一条失败路径：文件缺失 / 字段拼错 → 面板全黑或全透明，
// 而在 320x240 上这类错只能靠肉眼发现（日志里只会有一行"主题加载失败"）。
//
// 真要做第二套主题（夜间模式、无障碍高对比）时再加 `UITheme` 对象与
// `Load()`，使用点从 `kUiColors` 改成 `theme.colors` 即可。现在加，
// 就是给自己留一个"运行时能塞进 NaN"的口子。
//
// 因此本文件**纯头、没有 .cpp**。先例：framework/tilemap/Tilemap.h（纯头）、
// framework/grid/GridMover.h（纯头）。
//
// ============================================================================
// 图集契约
// ============================================================================
//
// 下面的像素矩形必须与 tools/gen_ui_atlas.py 的 REGIONS 逐项一致。
// 改布局 = 改脚本 + 改这里，跑一次生成器；绘制代码一行不用动。
//
// 生成器对 9-slice 的不变量做了断言（四角完整、边中段同色、中心纯色），
// 所以"面板拉伸后出现条纹"这类错在生成阶段就被挡住，不会流到运行时。

#include <string_view>

#include <glm/vec4.hpp>

#include "core/Types.h"

namespace eva {

// ---- 图集 ------------------------------------------------------------------

// 相对 assets/ 的路径，同时也是 ResourceManager 的键。
inline constexpr std::string_view kUiAtlasPath = "textures/ui_atlas.png";

// 图集是正方形（128x128），所以"像素 → UV"只需要一个除数。
// 换成非正方形时把这里拆成宽高两个常量即可，UiToUv 是唯一要改的地方。
inline constexpr float kUiAtlasSize = 128.0f;

// 面板：32x32，边距 8 —— 四角各 8x8 固定不动，中间 16x16 双向拉伸。
inline constexpr Rect kUiPanelRect{0.0f, 0.0f, 32.0f, 32.0f};
inline constexpr float kUiPanelInset = 8.0f;

// 光标 ▶ / 对话翻页 ▼ / 血条凹槽 / 血条填充（纯白，靠 tint 染色）。
inline constexpr Rect kUiCursorRect{32.0f, 0.0f, 8.0f, 8.0f};
inline constexpr Rect kUiArrowDownRect{40.0f, 0.0f, 8.0f, 8.0f};
inline constexpr Rect kUiBarSlotRect{48.0f, 0.0f, 16.0f, 8.0f};
inline constexpr Rect kUiBarFillRect{48.0f, 10.0f, 16.0f, 8.0f};

// ---- 像素矩形 → 归一化 UV --------------------------------------------------

// v 与像素 y **同向**（v=0 是图片首行），与 Sprite::uv 的约定一致，不翻转。
// 翻转是非必要操作：解码时 stb 给的就是首行在前的顺序，Spr​ite 也按这个顺序采样。
[[nodiscard]] constexpr Rect UiToUv(const Rect& pixelRect) noexcept {
    constexpr float inverse = 1.0f / kUiAtlasSize;
    return Rect{pixelRect.x * inverse, pixelRect.y * inverse,
                pixelRect.width * inverse, pixelRect.height * inverse};
}

// ---- 9-slice ---------------------------------------------------------------

// 九宫格的九个 UV 子矩形。
//
// 用具名字段而不是 `std::array<Rect, 9>`：下标写错（把右上角的 uv 贴到左下角）
// 编译照样过，只得到一个"边框花纹对不上"的面板；具名字段让这类错写不出来。
struct UiNineSlice {
    Rect topLeft{};
    Rect topRight{};
    Rect bottomLeft{};
    Rect bottomRight{};

    Rect top{};
    Rect right{};
    Rect bottom{};
    Rect left{};

    Rect center{};
};

// 从"整块图集区域 + 边距"切出九宫格。
//
// 契约：调用方保证目标尺寸 >= 2*边距。小于这个值时九宫格会互相重叠，
// 应由 UIPanel 退化成纯色矩形（那是 UIPanel 的判断，不是这里的）。
[[nodiscard]] constexpr UiNineSlice UiMakeNineSlice(const Rect& area, float inset) noexcept {
    const float x = area.x;
    const float y = area.y;
    const float w = area.width;
    const float h = area.height;
    const float innerW = w - 2.0f * inset;
    const float innerH = h - 2.0f * inset;

    UiNineSlice slice{};
    slice.topLeft = UiToUv(Rect{x, y, inset, inset});
    slice.topRight = UiToUv(Rect{x + w - inset, y, inset, inset});
    slice.bottomLeft = UiToUv(Rect{x, y + h - inset, inset, inset});
    slice.bottomRight = UiToUv(Rect{x + w - inset, y + h - inset, inset, inset});

    slice.top = UiToUv(Rect{x + inset, y, innerW, inset});
    slice.right = UiToUv(Rect{x + w - inset, y + inset, inset, innerH});
    slice.bottom = UiToUv(Rect{x + inset, y + h - inset, innerW, inset});
    slice.left = UiToUv(Rect{x, y + inset, inset, innerH});

    slice.center = UiToUv(Rect{x + inset, y + inset, innerW, innerH});
    return slice;
}

// 面板那一格的九宫格 UV——最常用，省得每个调用点重复算。
[[nodiscard]] constexpr UiNineSlice UiPanelSlice() noexcept {
    return UiMakeNineSlice(kUiPanelRect, kUiPanelInset);
}

// ---- 调色板 ----------------------------------------------------------------

// 面板与血条的**底色已经画在图集里**，这里的颜色只负责"整体调色"：
// - `panelTint` 纯白 = 原样显示；要禁用态就调 alpha，不必另画一张灰面板；
// - 血条填充是一块纯白，`barHp` / `barMp` 直接乘上去，一份像素出多种颜色。
struct UiColors {
    glm::vec4 text{0.94f, 0.96f, 1.00f, 1.0f};
    glm::vec4 textDim{0.55f, 0.58f, 0.72f, 1.0f};
    glm::vec4 textShadow{0.00f, 0.00f, 0.02f, 0.85f};
    glm::vec4 cursor{1.00f, 0.97f, 0.80f, 1.0f};

    glm::vec4 panelTint{1.0f, 1.0f, 1.0f, 1.0f};
    glm::vec4 backdrop{0.0f, 0.0f, 0.0f, 0.55f}; // 模态面板后面的压暗层

    glm::vec4 barHp{0.88f, 0.32f, 0.30f, 1.0f};
    glm::vec4 barMp{0.36f, 0.54f, 0.96f, 1.0f};
    glm::vec4 barSlotTint{1.0f, 1.0f, 1.0f, 1.0f};
};

// 不用 constexpr：glm::vec4 的构造函数在 MSVC 下不保证可常量求值，
// 而这些值只是九个 float4，静态初始化代价约等于零。
inline const UiColors kUiColors{};

// ---- 字体与度量 ------------------------------------------------------------
//
// UI 一律用 yahei16（16px 雅黑，行高 21）。
//
// **为什么不是 pixel8**（M6.5 修正）：pixel8.fnt 的 chars count=95，只有 ASCII，
// 一个汉字都没有。而 UI 的正式文本（对话、道具名、选项）全是中文，用它只会
// 得到一行行空白。pixel8 的正确用途仍然是 HUD / 调试这类 ASCII 场合。
//
// 代价是行高从 9 变成 21：320x240 一屏只排得下 11 行，对话框因此只能放
// **2 行**而不是计划里按 8px 字体估的 3 行。这条规格调整已记入 M6 实现记录。
//
// 只留行高一个数：yahei16 是比例字体（中文 16px、ASCII 8~10px、还有 1px 字距），
// 没有"统一步进"可言，硬编一个 advance 只会让排版代码在中文之间多塞空白。
inline constexpr std::string_view kUiFontId = "yahei16";
inline constexpr float kUiLineHeight = 21.0f; // fnt common: lineHeight

// 对话框：贴屏幕底、整宽减左右边距、2 行文本。
// 高度 72 仍取自 M6 计划；2 行 42 + 上下边距 16 = 58，还留 14px 余量。
inline constexpr float kDialogMargin = 8.0f;
inline constexpr float kDialogHeight = 72.0f;
inline constexpr int kDialogLines = 2;

} // namespace eva

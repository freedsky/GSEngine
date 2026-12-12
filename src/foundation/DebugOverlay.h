#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "assets/FontData.h"
#include "core/Types.h"
#include "foundation/TextRenderer.h"
#include "render/Camera2D.h"
#include "render/Renderer2D.h"

namespace eva {

class ITexture;
class IRenderer2D;

// 调试 HUD：左上角一块半透明黑底 + 白字，显示 fps、draw call、视口、音频状态。
//
// ---- 为什么是"组件"而不是 Layer ----
// 它要显示的是**某个渲染器**这一帧的统计（draw call / quad 数），
// 而这些数字只存在于那个渲染器里。做成独立 Layer 的话，要么拿不到别人的
// 渲染器，要么得把 renderer 塞进 EngineContext 变成全局状态。
// 所以这里走"谁想显示谁调用"：Layer 在自己的 EndScene 之后调 Draw()，
// 统计作为参数传进来，DebugOverlay 不认识场景、不认识 Application。
//
// ---- 独立场景 ----
// Draw 内部自己 BeginScene(HUD 相机)/EndScene。这样 HUD 永远是屏幕坐标，
// 游戏相机移动、缩放都不影响它——滚动地图上的调试信息不该跟着跑。
// 代价是每帧多一次 draw call，调试面板开着的时候可以接受。
//
// ---- 默认关闭 ----
// F1 切换（由调用方转发按键），因为调试面板盖住画面左上角。
class DebugOverlay {
public:
    // 一帧要显示的全部数据。由调用方填，DebugOverlay 只读。
    struct Info {
        Renderer2DStats stats{};              // 场景那一帧的统计
        Extent2D renderSize{320, 240};        // 渲染目标（虚拟分辨率）
        Extent2D windowSize{320, 240};        // 窗口物理尺寸
        bool audioValid = false;
        std::size_t sfxActive = 0;
        std::size_t sfxCapacity = 0;
        std::string_view bgm;                 // 当前 BGM 名，空表示没有
        std::size_t entityCount = 0;          // 当前场景的实体数（M5 计划要求的一项）
    };

    DebugOverlay() = default;
    ~DebugOverlay();

    DebugOverlay(const DebugOverlay&) = delete;
    DebugOverlay& operator=(const DebugOverlay&) = delete;

    // 借用字体与图集纹理，所有权不转移。
    //
    // 不在这里加载字体：调用方（游戏层）通常已经有一份 pixel8 的 FontData 与纹理，
    // 再让 HUD 自己读一遍文件和上传纹理是纯浪费。
    bool Init(const FontData& font, const ITexture* atlas);

    // 每帧调用：累计帧数与时间，每 kRefreshSeconds 结算一次。
    void Update(float deltaSeconds);

    // 在场景的 EndScene **之后**调用。
    //
    // 注意 stats 必须传**当前帧的副本**：Draw 内部会 BeginScene，
    // 而那一步会把渲染器的统计清零，传引用会读到清零后的值。
    void Draw(IRenderer2D& renderer, const Info& info);

    void SetVisible(bool visible) noexcept { m_Visible = visible; }
    void Toggle() noexcept { m_Visible = !m_Visible; }
    [[nodiscard]] bool IsVisible() const noexcept { return m_Visible; }
    [[nodiscard]] bool IsReady() const noexcept { return m_Text.IsReady(); }

    // 上一次结算出的 fps 与单帧毫秒。两者恒满足 fps × ms == 1000（见 .cpp 的说明）。
    [[nodiscard]] float Fps() const noexcept { return m_Fps; }
    [[nodiscard]] float FrameMs() const noexcept { return m_FrameMs; }

    // 当前显示的那几行文本。单测与排查用。
    [[nodiscard]] std::string_view Text() const noexcept { return m_Lines; }

    // 上次 Draw 出的面板尺寸（HUD 相机坐标，像素）。
    //
    // 存在的理由：别的调试可视化要在屏幕上找地方，而左上是面板的位置。
    // 让调用方拿一个"面板有多高"的数字去躲，比在调用方硬编码行数×行高可靠——
    // 面板内容一改（多一行音频、少一行视口），硬编码的数字就错了。
    // Draw 之前返回 0；面板不可见时也返回 0。
    [[nodiscard]] glm::vec2 PanelSize() const noexcept { return m_PanelSize; }

    // 只做字符串拼装，不碰渲染。独立出来是为了单测：不需要字体与纹理。
    [[nodiscard]] static std::string FormatText(float fps, float frameMs, const Info& info);

private:
    // 结算窗口。每秒几百帧的数字每帧都变，人眼根本读不出来；
    // 窗口同时也是一层平滑，不需要再加指数平均（见 .cpp）。
    static constexpr float kRefreshSeconds = 0.25f;

    void RebuildText(const Info& info);

    TextRenderer m_Text;
    Camera2D m_Camera;

    std::string m_Lines;

    // 最近一次结算的结果。
    float m_Fps = 0.0f;
    float m_FrameMs = 0.0f;

    // 当前窗口内累计的时间与帧数。fps = 帧数 / 时间。
    float m_WindowSeconds = 0.0f;
    int m_WindowFrames = 0;

    // 有新数字待显示。Draw 里只做文本重建，不参与统计。
    bool m_Dirty = true;

    // 最近一次 Draw 出的面板尺寸；面板关着时为 0。
    glm::vec2 m_PanelSize{0.0f, 0.0f};

    bool m_Visible = false;
};

} // namespace eva

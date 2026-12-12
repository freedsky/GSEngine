#include "render/Camera2D.h"

#include <glm/gtc/matrix_transform.hpp>

#include "core/Log.h"

namespace eva {
namespace {

// 缩放的合法区间。
//   - 太小（< 0.01）：可视范围大到几万个世界单位，几何精度开始不够；
//   - 太大（> 100）：一个像素对应 0.01 世界单位，实际是"放大到看不见东西"。
// 越界不是崩溃，而是会让 halfW/halfH 变成 0 或 inf，画面直接消失——
// 所以这里钳制，而不是放它过去。
constexpr float kMinZoom = 0.01f;
constexpr float kMaxZoom = 100.0f;

// 边界情况的告警只打一次。
// 这些条件往往是"每帧都成立"的（比如某帧起 viewport 一直是 0），
// 不设标志会在 330fps 下把日志刷爆，反而看不到真正的第一现场。
bool g_LoggedEmptyViewport = false;
bool g_LoggedZoomClamp = false;

} // namespace

void Camera2D::SetZoom(float zoom) noexcept {
    if (!(zoom > 0.0f)) {
        // 注意写成 !(zoom > 0) 而不是 (zoom <= 0)：
        // 这样 NaN 也会走进这个分支（NaN 的比较恒为 false），
        // 否则 NaN 会一路传到 ortho 里，得到一个全 NaN 的矩阵。
        if (!g_LoggedZoomClamp) {
            EVA_LOG_WARN("Camera2D: zoom={} 非法，已钳制到 {}", zoom, kMinZoom);
            g_LoggedZoomClamp = true;
        }
        m_Zoom = kMinZoom;
        return;
    }

    if (zoom < kMinZoom || zoom > kMaxZoom) {
        if (!g_LoggedZoomClamp) {
            EVA_LOG_WARN("Camera2D: zoom={} 超出 [{}, {}]，已钳制", zoom, kMinZoom, kMaxZoom);
            g_LoggedZoomClamp = true;
        }
    }
    m_Zoom = glm::clamp(zoom, kMinZoom, kMaxZoom);
}

glm::mat4 Camera2D::GetViewProjection() const {
    if (m_Viewport.IsEmpty()) {
        // 空视口下 glm::ortho 会算出 left == right，矩阵里出现 2/0 = inf，
        // 之后所有顶点都变成 NaN，且报错点离原因很远。
        // 这里提前返回单位矩阵：画面是错的，但至少是有限值，配合日志能立刻定位。
        if (!g_LoggedEmptyViewport) {
            EVA_LOG_WARN("Camera2D: viewport 为空 ({}x{})，返回单位矩阵",
                         m_Viewport.width, m_Viewport.height);
            g_LoggedEmptyViewport = true;
        }
        return glm::mat4(1.0f);
    }

    // 可视范围 = 视口尺寸的一半除以缩放，以 position 为中心向四周展开。
    const float halfW = static_cast<float>(m_Viewport.width) * 0.5f / m_Zoom;
    const float halfH = static_cast<float>(m_Viewport.height) * 0.5f / m_Zoom;

    // 参数顺序是 (left, right, bottom, top, near, far)。
    // bottom/top 故意反过来传：世界坐标 y 向下，世界最下方应映射到 NDC y=-1（屏幕底部），
    // 而 ortho 把 bottom 参数放到 NDC y=-1。传反了画面就上下颠倒。
    return glm::ortho(m_Position.x - halfW, m_Position.x + halfW,
                      m_Position.y + halfH, m_Position.y - halfH,
                      -1.0f, 1.0f);
}

glm::vec2 Camera2D::ScreenToWorld(const glm::vec2& screenPos) const {
    // 推导（假设无旋转，只有平移 + 等比缩放）：
    //   屏幕上视口中心 (viewport/2) 对应世界 position；
    //   屏幕每移动 1 像素，世界移动 1/zoom；
    //   两个坐标系 y 都向下，所以 y 分量不用取反。
    const glm::vec2 center{static_cast<float>(m_Viewport.width) * 0.5f,
                           static_cast<float>(m_Viewport.height) * 0.5f};
    return m_Position + (screenPos - center) / m_Zoom;
}

glm::vec2 Camera2D::WorldToScreen(const glm::vec2& worldPos) const {
    // 上式解一次 world 就得到这里：screen = center + (world - position) * zoom。
    // 两式互为代数逆，不含任何数值迭代，所以"互逆"是由推导保证的，
    // 而不是靠 glm::inverse 求出来再去验证误差。
    const glm::vec2 center{static_cast<float>(m_Viewport.width) * 0.5f,
                           static_cast<float>(m_Viewport.height) * 0.5f};
    return center + (worldPos - m_Position) * m_Zoom;
}

} // namespace eva

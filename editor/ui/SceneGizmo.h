#pragma once

// ---- 场景视图变换手柄（M14，ImGuizmo 封装）-----------------------------------
//
// 方案 A：只把 ImGuizmo 当"拖拽手柄"，选中边框 / 物理轮廓 / UI 覆盖层仍走
// SceneViewPanel 的自研绘制（ImGuizmo 是操控库，不是通用线框库）。
//
// 职责：
//   - 把选中实体的世界矩阵交给 ImGuizmo::Manipulate（2D 用正交视图矩阵，3D 用
//     m_Camera3D 的 view/projection），手柄画进场景视图窗口的 ImDrawList（压在
//     ImGui::Image 之上）；
//   - 把 Manipulate 改写后的世界矩阵回写为实体局部 Transform：位置取平移列、
//     旋转由 3×3 基向量正交化后 quat_cast、缩放取列长（含父级逆变换）；
//     2D 语义下只保留 XY 平移 + 绕 Z 旋转 + XY 缩放，Z 分量沿用拖动前的值，
//     避免数值噪声把纯 Z 旋转写成多轴欧拉；
//   - 一次拖拽 = 一条 TransformCommand：按下前抓 before，松手（IsUsing 变 false）
//     时若前后不同则通过 Result 返回 before/after，由调用方入撤销栈。
//
// 与 Unity 对齐的默认口径：W 移动 / E 旋转 / R 缩放；可切局部/世界；吸附默认关，
// 打开后 2D 平移 16 世界单位、3D 平移 0.25、旋转 15°、缩放 0.1。

#include <glm/glm.hpp>

#include "editor/core/SceneCommands.h"

namespace gs {
class Entity;
class Scene;
}

namespace gs::editor {

class SceneGizmo {
public:
    enum class Operation { Translate, Rotate, Scale };

    // 每帧由 SceneViewPanel 填入的视图上下文。
    struct Frame {
        glm::mat4 view{1.0f};
        glm::mat4 projection{1.0f};
        glm::vec2 rectMin{0.0f, 0.0f}; // 图像左上角（ImGui 屏幕坐标）
        glm::vec2 rectSize{0.0f, 0.0f};
        bool twoD = false;             // 2D 视图：只动 XY + 绕 Z
        bool orthographic = false;     // ImGuizmo 正交口径（2D 视图为 true）
        bool snapEnabled = false;
        bool allowInput = true;        // false（如按住 Alt 让位给相机）时只画不响应
        // R2-H：地形实体仅平移轴可用（rot/scale 置灰），强制 16 m 吸附并换算 gridOffset。
        bool terrainTranslateOnly = false;
    };

    struct Result {
        bool hovered = false;   // 鼠标在把手上或正在拖动：调用方让出拾取/相机操作
        bool usingNow = false;  // 正在拖动
        bool dragEnded = false; // 本帧刚结束一次拖动，且变换确实变了
        EntityId entity{};      // dragEnded 时的目标实体
        TransformValues before;
        TransformValues after;
        const char* commandName = ""; // "移动实体" / "旋转实体" / "缩放实体"
        // R2-H：terrainMove=true 时提交 TerrainMoveCommand（beforeOffset/afterOffset）。
        bool terrainMove = false;
        CellCoord beforeOffset{};
        CellCoord afterOffset{};
    };

    // 每帧调用一次（在 ImGui::Image 之后、拾取与相机交互之前）。entity 为空或
    // editable=false 时只做状态清理，不画手柄。UI 布局实体由调用方传 nullptr 排除。
    Result Update(gs::Entity* entity, bool editable, const Frame& frame);

    void SetOperation(Operation operation) noexcept { m_Operation = operation; }
    [[nodiscard]] Operation GetOperation() const noexcept { return m_Operation; }
    void SetLocalSpace(bool local) noexcept { m_LocalSpace = local; }
    [[nodiscard]] bool IsLocalSpace() const noexcept { return m_LocalSpace; }
    void SetSnapEnabled(bool enabled) noexcept { m_SnapEnabled = enabled; }
    [[nodiscard]] bool IsSnapEnabled() const noexcept { return m_SnapEnabled; }

    // 中断当前拖动（切换场景/开始播放/删除实体）：丢弃本次改动，不再提交撤销。
    // scene 非空且正在拖地形时把 gridOffset/位置还原到拖动前（不产生撤销记录）。
    void CancelDrag(gs::Scene* scene = nullptr) noexcept;

    // 2D 相机（Camera2D）的 view / projection 拆解：与 Camera2D::GetViewProjection
    // 逐元素等价（世界 y 向下 → NDC y 向上），满足 ImGuizmo 需要独立矩阵的接口。
    // width/height 是离屏 FBO 像素尺寸（决定宽高比与可视半宽）。
    static void Build2DMatrices(const glm::vec2& center, float zoom, int width, int height,
                                glm::mat4& outView, glm::mat4& outProjection);

private:
    Operation m_Operation = Operation::Translate;
    bool m_LocalSpace = false;
    bool m_SnapEnabled = false;
    bool m_Dragging = false;
    EntityId m_DragEntity{};
    TransformValues m_Before;
    const char* m_DragCommand = "";
    // R2-H 地形平移拖动状态
    bool m_DragTerrain = false;
    CellCoord m_DragTerrainBeforeOffset{};
};

} // namespace gs::editor

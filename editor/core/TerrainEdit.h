#pragma once

// ---- TerrainEdit（M17.3 地形编辑笔刷与撤销）---------------------------------
// 编辑器侧地形雕刻核心（不依赖 ImGui/SDL/GL，可无头单测）：
//   - 指针射线落点：遍历驻留地形 tile 的三角形做精确捡取；
//   - 覆盖计算：按世界坐标判定「顶点落入半径」的 tile（含边界邻 tile），
//     任一块未驻留（无 CPU tile/地形子实体）则不可用并给出原因（笔刷变灰）；
//   - stroke 状态机：按下开始（pin 全部覆盖 cell）→ 拖动逐帧写 CPU tile 数据
//     （跨 tile 以全局整数网格顶点为唯一键计算一次并写回所有副本，边界重复顶点逐位相等）
//     → 松开提交（自定义命令进 UndoStack + 标地形脏 + TerrainSystem::Invalidate）；
//     Esc/Alt/失焦/切换模式取消并逐 cell 还原开场快照；
//   - 主线程只写 CPU 数据并按节流 Invalidate 让 TerrainSystem 后台预算重建，不阻塞重建网格。

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "foundation/Terrain/TerrainTile.h"
#include "foundation/World/WorldLayout.h"
#include "framework/Entity.h"

namespace gs {
class TerrainSystem;
class WorldHost;
}

namespace gs::editor {

class UndoStack;

// 笔刷参数硬范围（SanitizeConfig 钳制 + UI 滑块共用，保证设置文件/滑块/内核同口径）。
inline constexpr float kTerrainBrushMinRadius = 0.25f;
inline constexpr float kTerrainBrushMaxRadius = 32.0f;
inline constexpr float kTerrainBrushMinStrength = 0.05f;
inline constexpr float kTerrainBrushMaxStrength = 100.0f;

struct TerrainEditConfig {
    BrushType brush = BrushType::Raise;
    float radius = 4.0f;
    float strength = 4.0f;
    float flattenHeight = 0.0f;
    bool flattenUseSampledHeight = true;
    int layerIndex = 0; // M17.4：PaintLayer 目标层 0..3（4 层上限）
};

struct TerrainEditInput {
    float dt = 0.0f;
    bool worldMode = false; // R2.4：组件模式可编辑上下文就绪（选中/绑定带 Terrain 组件的实体）
    bool editable = true;
    bool view3D = false;
    bool pointerInView = false;
    bool primaryPressed = false;
    bool primaryDown = false;
    bool altHeld = false;
    bool hasRay = false;
    glm::vec3 rayOrigin{0.0f};
    glm::vec3 rayDir{0.0f, 0.0f, -1.0f};
};

struct TerrainRayHit {
    bool hit = false;
    glm::vec3 point{0.0f};
    CellCoord cell{};
    float height = 0.0f;
    // R2 验收修复：命中的地形实体（多地形并存时笔刷按命中实体定位）。
    EntityId terrainEntity{};
    CellCoord worldCell{};
};

class TerrainEdit {
public:
    TerrainEdit();
    ~TerrainEdit();

    TerrainEdit(const TerrainEdit&) = delete;
    TerrainEdit& operator=(const TerrainEdit&) = delete;

    // 与驻留地形网格三角形求最近交点（未命中返回 false 且 out.hit=false）。
    [[nodiscard]] static bool RaycastTerrain(const WorldHost& host, const glm::vec3& origin,
                                             const glm::vec3& dir, TerrainRayHit& out);
    // R2 组件模式：命中 TerrainSystem 的活动地形（out.cell 为资产格号）。
    [[nodiscard]] static bool RaycastTerrain(TerrainSystem& terrain, const glm::vec3& origin,
                                             const glm::vec3& dir, TerrainRayHit& out);
    // 收集笔刷半径内「有顶点落入」的所有世界 cell：已驻留完整地形放 outCells，
    // 其余（未驻留/无地形/无地形实体）放 outMissing；两者均按 (y,x) 排序。
    static void GatherBrushCells(const WorldHost& host, float centerX, float centerZ, float radius,
                                 std::vector<CellCoord>& outCells,
                                 std::vector<CellCoord>& outMissing);
    // R2 组件模式：按活动 Terrain 组件 + 资产范围收集。
    static void GatherBrushCells(TerrainSystem& terrain, float centerX, float centerZ,
                                 float radius, std::vector<CellCoord>& outCells,
                                 std::vector<CellCoord>& outMissing);
    // R2 组件模式：按指定地形实体 + 其组件范围收集（多地形并存笔刷用）。
    static void GatherBrushCells(TerrainSystem& terrain, EntityId terrainEntity, float centerX,
                                 float centerZ, float radius, std::vector<CellCoord>& outCells,
                                 std::vector<CellCoord>& outMissing);

    void SetEnabled(bool enabled) noexcept;
    [[nodiscard]] bool IsEnabled() const noexcept;
    void SetConfig(const TerrainEditConfig& config);
    [[nodiscard]] const TerrainEditConfig& Config() const noexcept;

    // 每帧驱动（编辑器 3D 视图调用）：评估 hover/可用性并推进 stroke 状态机。
    void Update(WorldHost* host, TerrainSystem* terrain, UndoStack* undo,
                const TerrainEditInput& input);

    // 程序化/测试入口：返回 false 表示覆盖不全/参数无效/宿主不可用。
    [[nodiscard]] bool BeginStroke(WorldHost& host, TerrainSystem* terrain,
                                   const TerrainRayHit& hit);
    [[nodiscard]] bool ApplyStroke(WorldHost& host, TerrainSystem* terrain,
                                   const TerrainRayHit& hit, float dt);
    // 提交：有高度变化时压入撤销栈（undo 可空）、标地形脏并 Invalidate；返回是否提交了变化。
    [[nodiscard]] bool EndStroke(WorldHost& host, TerrainSystem* terrain, UndoStack* undo);
    // 取消：逐 cell 还原开场快照、清 pin；若已做过预览 Invalidate 则恢复后台重建。
    void CancelStroke(WorldHost* host, TerrainSystem* terrain);
    // 仅清本对象运行态（不碰宿主数据；宿主关闭/销毁前调用）。
    void ResetRuntime();

    // ---- R2 组件模式重载（不依赖 WorldHost；数据来自 TerrainSystem 的活动地形/资产）----
    void Update(TerrainSystem* terrain, UndoStack* undo, const TerrainEditInput& input);
    [[nodiscard]] bool BeginStroke(TerrainSystem* terrain, const TerrainRayHit& hit);
    [[nodiscard]] bool ApplyStroke(TerrainSystem* terrain, const TerrainRayHit& hit, float dt);
    [[nodiscard]] bool EndStroke(TerrainSystem* terrain, UndoStack* undo);
    void CancelStroke(TerrainSystem* terrain);

    [[nodiscard]] bool IsStroking() const noexcept;
    [[nodiscard]] const TerrainRayHit& HoverHit() const noexcept;
    [[nodiscard]] bool IsAvailable() const noexcept;
    [[nodiscard]] const std::string& UnavailableReason() const noexcept;
    [[nodiscard]] const std::vector<CellCoord>& CoverageCells() const noexcept;
    [[nodiscard]] const std::vector<CellCoord>& MissingCells() const noexcept;
    // 当前笔刷 stroke 已触碰（含边界邻）并 pin 的 cell，按 (y,x) 排序。
    [[nodiscard]] const std::vector<CellCoord>& StrokePins() const noexcept;

private:
    struct Impl;
    void UpdateInternal(UndoStack* undo, const TerrainEditInput& input);
    [[nodiscard]] bool BeginStrokeInternal(const TerrainRayHit& hit);
    [[nodiscard]] bool ApplyStrokeInternal(const TerrainRayHit& hit, float dt);
    [[nodiscard]] bool EndStrokeInternal(UndoStack* undo);
    void CancelStrokeInternal();
    std::unique_ptr<Impl> m_Impl;
};

} // namespace gs::editor

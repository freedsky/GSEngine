#pragma once

namespace gs {

class Mesh;

// ---- PrimitiveMeshCache -----------------------------------------------------
// 进程级共享的单位图元网格缓存（M8.2）：
//   - 单位立方体（边长 1，中心原点）与单位平面（XZ 平面 y=0，1×1，法线 +Y）各一份；
//   - M15.6：地形夹具（foundation/TerrainFixture.h，64×64 m 高度场，512×512 顶点）一份；
//   - 尺寸不进缓存 key——实体尺寸走模型矩阵缩放（MeshRenderer.size），GPU 网格全局唯一；
//     地形网格本身即 64 m 世界尺度，size 作为整体缩放（默认 1 = 64 m）；
//   - 首次访问时经 Mesh::Create（与 Renderer3DFactory 走同一条激活后端资源通路）懒创建，
//     因此必须已有激活的图形后端；创建失败返回 nullptr（组件收集时按无网格跳过）。
//
// 生命周期：缓存持有 GPU 资源，析构晚于图形后端销毁会踩已释放的后端。
// 宿主/编辑器在退出时（**图形后端仍存活**、场景与渲染器释放后）显式调用 Clear()；
// Clear 之后再次访问会重新创建（不会在正常退出路径之后发生）。
class PrimitiveMeshCache {
public:
    [[nodiscard]] static const Mesh* Box();
    [[nodiscard]] static const Mesh* Plane();
    // M15.6：地形夹具网格（512×512 顶点，世界范围 X/Z ∈ [-32, 32]；见 TerrainFixture.h）。
    [[nodiscard]] static const Mesh* Terrain();

    // 释放缓存的 GPU 网格（必须在图形后端关闭前调用）。可重复调用。
    static void Clear();
};

} // namespace gs

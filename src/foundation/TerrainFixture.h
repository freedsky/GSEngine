#pragma once

// ---- TerrainFixture（M15.6）-------------------------------------------------
// 开放世界验收靶的地形夹具：512×512 顶点的手写确定性高度场（无随机、无外部高度图）。
//
// 用途（方案书 §M15.6.3）：
//   - 作为 MeshRenderer::Primitive::Terrain 的共享网格（PrimitiveMeshCache::Terrain），
//     demo_lighting.scene 的「地形 + 光照」联合场景用它做起伏地面；
//   - 高度函数 TerrainHeight(worldX, worldZ) 同时供场景作者/测试摆角色、道具、光源与相机
//     （地形网格世界范围 X/Z ∈ [-32, 32]，高度以 y=0 为基准上下起伏）。
//
// 地形特征（全为解析式，手写参数）：
//   - 起伏丘陵：三组不同频率/方向的正弦叠加；
//   - 北侧远山脊：z < -10 逐渐抬升（最高约 +6 m）；
//   - 聚光洞穴盆地：中心 (-11, -7)，半径约 6.5 m 的碗状洼地（最深约 -2.4 m）+ 外缘环形岩唇；
//   - 远南缓坡：z > 8 的缓慢起伏；
//   - 中央广场：半径 5 m 内完全压平到 RawHeight(0,0)，半径 9 m 处平滑接回丘陵
//     （角色与主光落在平地上，便于目测阴影/光照）。
//
// 网格口径：每边 kTerrainGridSize 个顶点，世界边长 kTerrainWorldExtent 米（x/z 居中于原点），
// 法线由高度场中心差分得到（+Y 朝上），UV = 归一化 (u 沿 +X, v 沿 +Z)，可平铺草地贴图。

#include "render/Mesh.h"

namespace gs {

// 每边顶点数（512×512 顶点；511×511 个四边形 = 522,242 个三角形）。
inline constexpr int kTerrainGridSize = 512;
// 世界边长（米）：X/Z ∈ [-32, 32]。
inline constexpr float kTerrainWorldExtent = 64.0f;

// 地形高度（米）：世界坐标 (worldX, worldZ) → y。定义域外按解析式自然延伸，不做裁剪。
[[nodiscard]] float TerrainHeight(float worldX, float worldZ) noexcept;

// 地形法线（单位向量，+Y 朝上；中心差分，步长 0.25 m）。
[[nodiscard]] glm::vec3 TerrainNormal(float worldX, float worldZ) noexcept;

// 生成地形夹具的 CPU 网格数据：kTerrainGridSize × kTerrainGridSize 顶点 +
// 2 × (kTerrainGridSize-1)^2 个三角形（u32 索引，逆时针绕序，+Y 向上）。
[[nodiscard]] MeshData MakeTerrainMeshData();

// M16.3：夹具全局顶点网格的 XZ 采样坐标（col/row ∈ [0, gridSize-1]）。
// 整幅 MakeTerrainMeshData 与 TerrainPatch 构网共用这一处 float 运算序列，
// 保证 patch 顶点与整幅网格对应顶点逐位一致（含 FMA 收缩等代码生成差异的规避）。
[[nodiscard]] inline glm::vec2 TerrainGridXZ(int col, int row, int gridSize, float extent) noexcept {
    const int cellsPerSide = gridSize - 1;
    const float halfExtent = extent * 0.5f;
    const float u = static_cast<float>(col) / static_cast<float>(cellsPerSide);
    const float v = static_cast<float>(row) / static_cast<float>(cellsPerSide);
    return glm::vec2{-halfExtent + u * extent, -halfExtent + v * extent};
}

} // namespace gs

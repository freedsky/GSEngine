#pragma once

// ---- TerrainCodec（M17.1 地形数据 v2 编解码 + v1 只读兼容）---------------------
// GSCP TERRAIN 段 v2 负载：固定 68 B 头 + 变长体，小端、规范确定性字节流。
//
// 头（68 B）:
//   u16 version=2 / u16 flags=0 / u16 grid=17 / u8 layerCount(0..4) / u8 receiveLight(0/1)
//   i32 cellX / i32 cellY
//   f32 cellSize（恒 16.0 == kWorldCellSize）
//   f32 tint[4]
//   4 × { u32 textureLen; f32 uvScale }   // 32 B；未用层 textureLen=0、uvScale=0
// 体:
//   按 layer 0..3 顺序写 texturePath UTF-8 字节（单路径 ≤4096，未用层为空）
//   17² 个 f32 heights（行主序 row→Z, col→X；1156 B）
//   17²×4 个 u8 weights（每顶点 4 层，和 ≤255；未用层必须为 0；1156 B）
//   尾部长度必须恰好等于「路径总字节 + 1156 + 1156」。
//
// 兼容：DecodeTerrainTile 识别 version=1（旧 TerrainPatch 段），调用 v1 解码器后
// 把高度按 patch 网格双线性重采样到 17×17，材质转 layer0，权重 layer0=255，cell 由
// patch 世界包围盒中心推出。旧包只读兼容，新写一律 v2。

#include <cstddef>
#include <string>
#include <vector>

#include "core/Types.h"
#include "foundation/Terrain/TerrainTile.h"

namespace gs {

inline constexpr u16 kTerrainTileVersion = 2;
inline constexpr u16 kTerrainV1Version = 1;
inline constexpr usize kTerrainTileHeaderSize = 68;
inline constexpr usize kTerrainTileHeightBytes = kTerrainTileHeightCount * sizeof(float); // 1156
inline constexpr usize kTerrainTileWeightBytes = kTerrainTileWeightCount * sizeof(u8);    // 1156
inline constexpr usize kTerrainTileMaxTexturePath = 4096;

// TERRAIN 段 v2 负载编码（规范字节流，确定性）。形状/数值非法 → 记录 GS_LOG_ERROR 返回空。
[[nodiscard]] std::vector<u8> EncodeTerrainTile(const TerrainTileData& tile);

// TERRAIN 段负载解码（version=2 严格校验；version=1 走只读兼容迁移）。
// 失败返回 false，记录 GS_LOG_ERROR，写 error，out 保持原样。
[[nodiscard]] bool DecodeTerrainTile(const u8* data, usize size, TerrainTileData& out,
                                     std::string* error = nullptr);
[[nodiscard]] bool DecodeTerrainTile(const std::vector<u8>& bytes, TerrainTileData& out,
                                     std::string* error = nullptr);

} // namespace gs

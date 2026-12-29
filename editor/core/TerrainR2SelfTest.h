#pragma once

// ---- TerrainR2SelfTest（R2 地形组件化无头自测）--------------------------------
// 覆盖：Terrain 组件 JSON 往返与旧档不变、TerrainDataAsset 读写/脏跟踪/EnsureRange/
// 坏数据拒载、TerrainSystem 组件模式（流送关全驻留 / 流送开锚点环 / chunk 内部实体 /
// gridOffset 平移 / Raycast / GatherBrushCells / 碰撞同步 / SaveDirtyAssets / Unbind）。
// 不建窗、不需要图形后端。
//
// 入口：GSEngineEditor.exe --selftest=r2（或 --selftest=all）。

namespace gs::editor {

int RunTerrainR2SelfTest();

} // namespace gs::editor

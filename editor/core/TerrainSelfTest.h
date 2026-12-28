#pragma once

// ---- TerrainSelfTest（M16.3 地形进 cell 的无头自测）---------------------------
// 覆盖：TerrainFixture 512²→cell patch 切分（顶点/高度/三角形与整幅网格逐位一致、边界共享）、
// TERRAIN 段编解码往返与坏数据拒载、GSCP 包内携带 TERRAIN 段、world_demo 生成工具
// （64 cell 清单 + 16 地形 patch + 实体分 cell + 确定性）。不建窗、不需要图形后端。
//
// 入口：GSEngineEditor.exe --selftest=terrain（或 --selftest=all）。
// 返回失败断言数（0 = 通过）。

namespace gs::editor {

int RunTerrainSelfTest();

} // namespace gs::editor

#pragma once

// ---- RenderCheck（M16.0 离屏确定性帧对比工具）-------------------------------
// 给渲染路径改造立一把"尺子"：同一后端、同一场景、同配置下取固定第 N 帧的像素哈希，
// 改造前后逐位一致即红线通过（跨后端只比截图目测：GL↔VK 着色器/定点路径本来就不保证逐位）。
//
// 命令行（编辑器）：
//   --rendercheck=<scene>   进入帧哈希模式（相对 assets/ 或绝对路径），跳过 ImGui 与编辑器叠加层，
//                           走 SceneViewPanel 同一套离屏渲染，跑满 N 帧后回读 RGBA8 → 哈希 → 关窗
//   --frame=N               取第 N 帧（1 起，默认 64）
//   --size=WxH              离屏分辨率（默认 1280x720）
//   --view=auto|2d|3d       视图模式（auto：场景含 Camera 实体走 3D 并用该相机，否则 2D 默认视角）
//   --out=<bmp>             可选：把第 N 帧写成 32bpp BMP 供目测
//
// 确定性口径：编辑态（不驱动组件逻辑）、固定相机、固定分辨率、默认渲染设置（阴影默认/后处理关/
// 调试视图 Lit/合光上限自动）、固定步长 1/60。
//
// 本文件不依赖 imgui，可脱离窗口单测（editor/core 层次约定）。

#include <string>
#include <vector>

#include "core/Types.h"

namespace gs::editor {

struct RenderCheckOptions {
    std::string scenePath;  // --rendercheck=<path>；空 = 非场景模式
    std::string outputPath; // --out=<bmp>；空 = 不写图
    int frame = 64;         // 第 N 帧（1 起）
    int width = 1280;
    int height = 720;
    std::string view = "auto"; // auto | 2d | 3d

    // ---- M16.3 世界模式（流送地形进 cell）----
    // --rendercheck-world=<world>：空场景 + WorldHost 流送挂载，第 N 帧（且流送收敛后）回读哈希；
    // 缺省锚点 = 场景 Camera 实体位置（cell 未加载时锚点 (0,0,0)），3D 视图强制场景相机。
    std::string worldPath;
    // --worldwalk[=<秒>]：世界走查（>0 启用）：相机 60 s（默认）匀速穿越地形，逐帧统计帧耗时；
    // 与 --rendercheck-world 互斥语义上取走查（worldPath 缺省 worlds/world_demo/world_demo.world）。
    float walkSeconds = 0.0f;   // 0 = 不走走查
    std::string walkOutDir;     // --walk-out=<dir>：按 --walk-interval 写 BMP 采样（可为空）
    float walkInterval = 5.0f;  // --walk-interval=<秒>：走查采样间隔（默认 5 s）
    // --lod0：M17.2 TerrainSystem 强制世界模式全部驻留地形 tile 使用 LOD0（无级差边 → 无裙边）。
    bool forceTerrainLod0 = false;
    // --lod-scene=corner|lod2：M17.2 LOD 验收场景——相机置于东北角 cell(1,1) 看原点，
    // 流送/选级锚点随之为 cell(1,1)；corner=默认阈值（4 LOD0 + 12 LOD1），
    // lod2=阈值收紧为 lod0MaxRing=1/lod1MaxRing=1（4 LOD0 + 12 LOD2）。
    // 需与 --rendercheck-world 同用（仅世界哈希模式）。
    std::string lodScene;

    [[nodiscard]] bool WorldMode() const noexcept {
        return !worldPath.empty() || walkSeconds > 0.0f;
    }
    [[nodiscard]] bool Active() const noexcept {
        return !scenePath.empty() || WorldMode();
    }
    [[nodiscard]] bool Walk() const noexcept { return walkSeconds > 0.0f; }
};

// FNV-1a 64-bit 像素哈希（输入为 RGBA8 字节流，长度应为 width*height*4）。
[[nodiscard]] u64 HashPixels(const std::vector<u8>& rgba) noexcept;

// 16 位大写十六进制（如 "A3F19C0B7D2E4F68"）。
[[nodiscard]] std::string FormatHash(u64 hash);

// 写 32bpp BI_RGB BMP（输入 RGBA8 自顶向下；输出自底向上 BGRA，alpha 原样写入保留字节）。
// 失败（打不开文件/数据长度不符）返回 false。
[[nodiscard]] bool WriteBmp(const std::string& path, int width, int height,
                            const std::vector<u8>& rgba);

} // namespace gs::editor

#include "editor/ui/TerrainPanel.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#include "imgui.h"

#include "assets/AssetPaths.h"
#include "editor/core/EditorContext.h"
#include "editor/core/HeightmapImport.h"
#include "editor/ui/EditorLayout.h"
#include "framework/Scene.h"
#include "framework/Terrain/Terrain.h"
#include "framework/Terrain/TerrainDataAsset.h"
#include "framework/Terrain/TerrainSystem.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

std::string FormatCells(const std::vector<CellCoord>& cells) {
    std::string out;
    for (std::size_t i = 0; i < cells.size(); ++i) {
        if (i > 0u) {
            out += ", ";
        }
        out += std::format("({},{})", cells[i].x, cells[i].y);
    }
    return out;
}

bool InputString(const char* label, std::string& value, std::size_t maxLength = 260) {
    char buffer[512]{};
    const std::size_t length = std::min(value.size(), sizeof(buffer) - 1u);
    std::memcpy(buffer, value.data(), length);
    buffer[length] = '\0';
    if (ImGui::InputText(label, buffer, sizeof(buffer))) {
        value.assign(buffer);
        if (value.size() > maxLength) {
            value.resize(maxLength);
        }
        return true;
    }
    return false;
}

} // namespace

void TerrainPanel::Draw(EditorContext& ctx) {
    if (!ctx.showTerrain) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float width = 400.0f;
    const float height = std::clamp(viewport->WorkSize.y * 0.80f, 520.0f, 780.0f);
    const float x = std::max(viewport->WorkPos.x + 16.0f,
                             viewport->WorkPos.x + viewport->WorkSize.x - 480.0f - 24.0f -
                                 width - 12.0f);
    ImGui::SetNextWindowPos(ImVec2(x, viewport->WorkPos.y + 48.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(kTerrainWindow, &ctx.showTerrain)) {
        gs::TerrainSystem* sys = ctx.terrainSystem.get();
        gs::Entity* selected =
            ctx.scene != nullptr ? ctx.scene->Find(ctx.selection.Primary()) : nullptr;
        gs::Terrain* terrainComp = selected != nullptr ? selected->Get<gs::Terrain>() : nullptr;
        if (sys == nullptr || !sys->IsComponentMode() || selected == nullptr ||
            terrainComp == nullptr) {
            ImGui::TextDisabled("未选中带 Terrain 组件的实体");
            ImGui::TextWrapped("在 层级 面板选中一个地形实体，或用「＋ 地形」创建地形后，"
                               "可在此启用 3D 地形雕刻。");
            ImGui::End();
            return;
        }
        // 笔刷目标即当前选中的地形实体（切换选中时先取消进行中的 stroke，避免写入错目标）。
        if (sys->ActiveTerrainEntity() != selected->id) {
            if (ctx.terrainEdit.IsStroking()) {
                ctx.terrainEdit.CancelStroke(sys);
            }
            sys->SetActiveTerrain(selected->id);
        }
        gs::TerrainDataAsset* asset = sys->AssetOf(selected->id);
        if (asset == nullptr || !asset->IsLoaded()) {
            ImGui::TextDisabled("地形资产尚未就绪或加载失败");
            ImGui::TextWrapped("资产路径: %s", terrainComp->assetPath.c_str());
            ImGui::End();
            return;
        }

        if (m_SyncedTerrain != selected->id || m_SyncedAsset != asset) {
            m_SyncedTerrain = selected->id;
            m_SyncedAsset = asset;
            m_LayerSynced = false;
            m_LayerStatus.clear();
            m_ImportStatus.clear();
        }
        if (!m_LayerSynced) {
            const gs::TerrainAssetMeta& meta = asset->Meta();
            const TerrainTileData* first = asset->Tile(meta.tileMin);
            if (first != nullptr) {
                for (std::size_t i = 0; i < 4; ++i) {
                    if (i < first->layerCount) {
                        m_LayerPaths[i] = first->layers[i].texturePath;
                        m_LayerUvScales[i] = first->layers[i].uvScale > 0.0f
                                                 ? first->layers[i].uvScale
                                                 : 8.0f;
                    } else {
                        m_LayerPaths[i].clear();
                        m_LayerUvScales[i] = 8.0f;
                    }
                }
                m_LayerSynced = true;
            }
        }

        bool enabled = ctx.terrainEdit.IsEnabled();
        if (ImGui::Checkbox("启用地形编辑（3D 视图左键拖动雕刻）", &enabled)) {
            ctx.terrainEdit.SetEnabled(enabled);
            if (!enabled) {
                ctx.terrainEdit.CancelStroke(sys);
            }
        }
        ImGui::TextDisabled("Alt+左键仍用于旋转视角；松开左键提交一笔，Ctrl+Z 可撤销");

        TerrainEditConfig cfg = ctx.terrainEdit.Config();
        bool configChanged = false;
        ImGui::BeginDisabled(ctx.terrainEdit.IsStroking());
        ImGui::SeparatorText("笔刷");
        static constexpr BrushType kBrushes[5] = {BrushType::Raise, BrushType::Lower,
                                                  BrushType::Smooth, BrushType::Flatten,
                                                  BrushType::PaintLayer};
        for (int i = 0; i < 5; ++i) {
            if (i > 0) {
                ImGui::SameLine();
            }
            const bool selected = cfg.brush == kBrushes[i];
            if (selected) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4{0.86f, 0.50f, 0.14f, 1.0f});
            }
            if (ImGui::Button(TerrainBrushTypeName(kBrushes[i]), ImVec2(64.0f, 0.0f))) {
                cfg.brush = kBrushes[i];
                configChanged = true;
            }
            if (selected) {
                ImGui::PopStyleColor();
            }
        }
        if (ImGui::SliderFloat("半径 (m)", &cfg.radius, kTerrainBrushMinRadius,
                               kTerrainBrushMaxRadius, "%.2f")) {
            configChanged = true;
        }
        if (ImGui::SliderFloat("强度", &cfg.strength, kTerrainBrushMinStrength,
                               kTerrainBrushMaxStrength, "%.2f")) {
            configChanged = true;
        }
        if (cfg.brush == BrushType::PaintLayer) {
            int layerDisplay = cfg.layerIndex + 1;
            if (ImGui::SliderInt("绘制目标层", &layerDisplay, 1, 4)) {
                cfg.layerIndex = layerDisplay - 1;
                configChanged = true;
            }
            ImGui::TextDisabled("最多 4 层（每顶点 4 层权重自动归一化，未用层权重 0）");
        }
        if (cfg.brush == BrushType::Flatten) {
            if (ImGui::Checkbox("压平使用首击采样高度", &cfg.flattenUseSampledHeight)) {
                configChanged = true;
            }
            if (!cfg.flattenUseSampledHeight) {
                if (ImGui::SliderFloat("压平目标高度 (m)", &cfg.flattenHeight, -32.0f, 64.0f,
                                       "%.2f")) {
                    configChanged = true;
                }
            }
        }
        if (ImGui::Button("恢复默认笔刷参数")) {
            cfg = TerrainEditConfig{};
            configChanged = true;
        }
        ImGui::TextDisabled("笔刷参数自动保存到 editor.settings.json，下次启动恢复");
        ImGui::EndDisabled();
        if (configChanged) {
            ctx.terrainEdit.SetConfig(cfg);
        }

        ImGui::SeparatorText("材质层（上限 4 层）");
        ImGui::TextDisabled("layer0 = 基础贴图；空路径回退白纹理；应用会写入全部驻留 tile");
        for (int i = 0; i < 4; ++i) {
            ImGui::PushID(i);
            ImGui::Text("层 %d", i + 1);
            ImGui::SameLine(60.0f);
            ImGui::SetNextItemWidth(220.0f);
            InputString("##path", m_LayerPaths[static_cast<std::size_t>(i)]);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(78.0f);
            ImGui::SliderFloat("uvScale", &m_LayerUvScales[static_cast<std::size_t>(i)], 0.5f,
                               32.0f, "%.1f");
            ImGui::PopID();
        }
        ImGui::BeginDisabled(ctx.terrainEdit.IsStroking());
        const bool applyLayersPressed = ImGui::Button("应用材质层到地形资产（全部 tile）");
        ImGui::EndDisabled();
        if (applyLayersPressed) {
            int configured = 1;
            for (int i = 0; i < 4; ++i) {
                if (!m_LayerPaths[static_cast<std::size_t>(i)].empty()) {
                    configured = std::max(configured, i + 1);
                }
            }
            sys->SetActiveTerrain(selected->id);
            int changedTiles = 0;
            int failedTiles = 0;
            const std::vector<CellCoord> allTiles = asset->AllTiles();
            for (const CellCoord& coord : allTiles) {
                const TerrainTileData* tile = asset->Tile(coord);
                if (tile == nullptr) {
                    continue;
                }
                TerrainTileData updated = *tile;
                const int newCount = std::max<int>(updated.layerCount, configured);
                updated.layerCount = static_cast<u8>(newCount);
                for (int i = 0; i < 4; ++i) {
                    TerrainLayer& layer = updated.layers[static_cast<std::size_t>(i)];
                    if (i < newCount) {
                        layer.texturePath = m_LayerPaths[static_cast<std::size_t>(i)];
                        float scale = m_LayerUvScales[static_cast<std::size_t>(i)];
                        if (!std::isfinite(scale) || !(scale > 0.0f)) {
                            scale = 8.0f;
                        }
                        layer.uvScale = scale;
                    } else {
                        layer.texturePath.clear();
                        layer.uvScale = 0.0f;
                    }
                }
                if (updated == *tile) {
                    continue;
                }
                if (asset->SetTile(coord, std::move(updated))) {
                    sys->NotifyActiveTileReplaced(coord);
                    ++changedTiles;
                } else {
                    ++failedTiles;
                }
            }
            m_LayerStatus = std::format("材质层已应用：更新 {} tile{}", changedTiles,
                                        failedTiles > 0 ? std::format("，失败 {}", failedTiles)
                                                        : std::string{});
        }
        if (!m_LayerStatus.empty()) {
            ImGui::TextWrapped("%s", m_LayerStatus.c_str());
        }

        ImGui::SeparatorText("导入高度图（16bit 灰度 PNG → 16×16 tile 世界）");
        ImGui::SetNextItemWidth(280.0f);
        InputString("高度图", m_HeightmapPath);
        ImGui::SetNextItemWidth(180.0f);
        InputString("世界名", m_ImportWorldName);
        ImGui::SetNextItemWidth(280.0f);
        InputString("首层贴图(0)", m_ImportLayer0);
        ImGui::SetNextItemWidth(280.0f);
        InputString("第二层贴图(1)", m_ImportLayer1);
        ImGui::SliderFloat("高度缩放 (m)", &m_ImportHeightScale, 1.0f, 64.0f, "%.1f");
        if (ImGui::Button("导入并生成世界")) {
            const std::string name =
                m_ImportWorldName.empty() ? std::string{"heightmap_world"} : m_ImportWorldName;
            std::string outDir = AssetPaths::PathOf("worlds/" + name);
            if (outDir.empty()) {
                outDir = "worlds/" + name;
            }
            if (FileSystem::Exists(outDir + "/" + name + ".world")) {
                m_ImportStatus = "目标世界已存在，请换一个世界名: " + name;
            } else {
                HeightmapImportOptions options;
                options.heightScale = m_ImportHeightScale;
                // 高度以 0 附近居中，编辑器默认 3D 视角（y=2.5 看向原点）可直接俯视地形。
                options.baseHeight = -m_ImportHeightScale * 0.5f;
                options.layerTexturePaths[0] = m_ImportLayer0;
                options.layerTexturePaths[1] = m_ImportLayer1;
                options.centerOrigin = true;
                HeightmapImportStats stats;
                std::string error;
                if (GenerateWorldFromHeightmap(m_HeightmapPath, name, outDir, options, &stats,
                                               &error)) {
                    m_ImportStatus = std::format(
                        "已生成 {}/{}.world | {}x{} tile（{} cell，高度 {:.1f}..{:.1f} m），"
                        "请用文件→打开世界或 world.open {} 打开",
                        outDir, name, stats.tilesX, stats.tilesY, stats.cells, stats.minHeight,
                        stats.maxHeight, name);
                } else {
                    m_ImportStatus = "导入失败: " +
                                     (error.empty() ? std::string{"未知错误"} : error);
                }
            }
        }
        if (!m_ImportStatus.empty()) {
            ImGui::TextWrapped("%s", m_ImportStatus.c_str());
        }

        ImGui::SeparatorText("状态");
        const gs::TerrainSystem::TerrainStats& ts = sys->Stats();
        ImGui::Text("驻留地形 tile %d/%d | 地形脏 %d", ts.residentTiles, ts.totalTiles,
                    sys->DirtyTileCount());
        ImGui::TextDisabled("资产: %s | 网格偏移 (%d, %d)", terrainComp->assetPath.c_str(),
                            terrainComp->gridOffset.x, terrainComp->gridOffset.y);
        ImGui::SameLine();
        ImGui::TextDisabled("(Ctrl+S 保存)");

        const TerrainRayHit& hover = ctx.terrainEdit.HoverHit();
        if (hover.hit) {
            const CellCoord worldCell = OffsetCell(hover.cell, terrainComp->gridOffset);
            ImGui::Text("命中 tile (%d, %d) 世界格 (%d, %d)  坐标 (%.2f, %.2f)  高度 %.2f",
                        hover.cell.x, hover.cell.y, worldCell.x, worldCell.y, hover.point.x,
                        hover.point.z, hover.height);
        } else {
            ImGui::TextDisabled("指针未命中已驻留地形");
        }
        const std::vector<CellCoord>& coverage = ctx.terrainEdit.CoverageCells();
        if (!coverage.empty()) {
            ImGui::TextWrapped("覆盖 cell %zu：%s", coverage.size(),
                               FormatCells(coverage).c_str());
        }
        const std::vector<CellCoord>& missing = ctx.terrainEdit.MissingCells();
        if (!missing.empty()) {
            ImGui::TextColored(ImVec4{1.0f, 0.62f, 0.25f, 1.0f}, "未驻留 cell %zu：%s",
                               missing.size(), FormatCells(missing).c_str());
        }

        if (ctx.terrainEdit.IsAvailable()) {
            ImGui::TextColored(ImVec4{0.35f, 0.88f, 0.50f, 1.0f}, "笔刷可用（覆盖 %zu cell）",
                               coverage.size());
        } else if (!ctx.terrainEdit.UnavailableReason().empty()) {
            ImGui::TextColored(ImVec4{1.0f, 0.62f, 0.25f, 1.0f}, "%s",
                               ctx.terrainEdit.UnavailableReason().c_str());
        } else {
            ImGui::TextDisabled("未就绪");
        }
        if (ctx.terrainEdit.IsStroking()) {
            ImGui::TextColored(ImVec4{1.0f, 0.68f, 0.25f, 1.0f},
                               "编辑中：已触碰 %zu cell（松开左键提交，Esc 取消）",
                               ctx.terrainEdit.StrokePins().size());
        } else if (enabled) {
            ImGui::TextDisabled("按住左键拖动开始一笔编辑");
        }
    }
    ImGui::End();
}

} // namespace gs::editor

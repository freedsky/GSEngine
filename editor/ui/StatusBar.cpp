#include "editor/ui/StatusBar.h"

#include "imgui.h"
// BeginViewportSideBar 在 imgui_internal.h（主菜单栏底层也用它）。
#include "imgui_internal.h"

#include <algorithm>
#include <format>
#include <string>

#include "app/EngineContext.h"
#include "core/Profiler.h"
#include "editor/core/EditorContext.h"
#include "framework/World/WorldHost.h"
#include "render/GraphicsApi.h"

namespace gs::editor {

void StatusBar::Draw(const EditorContext& ctx) {
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float height = ImGui::GetFrameHeight();
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar |
                                   ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_MenuBar;

    // 注意：BeginViewportSideBar 内部就是 Begin()，无论返回值如何都必须配 End()。
    const bool open = ImGui::BeginViewportSideBar("##GSEngineStatusBar", viewport,
                                                  ImGuiDir_Down, height, flags);
    if (open && ImGui::BeginMenuBar()) {
        const double avgMs = Profiler::Get().AverageFrameMs(60);
        const double fps = avgMs > 0.0 ? 1000.0 / avgMs : 0.0;
        const Extent2D size = ctx.engine.renderSize;

        // 场景路径 + Dirty 星号（Dirty = UndoStack::Revision != 存档点）
        const std::string sceneText =
            ctx.files.HasPath() ? ctx.files.Path() : std::string{"(空场景)"};
        const char* dirtyMark = ctx.IsDirty() ? " *" : "";

        // 播放状态（M3.7）：编辑 / 播放中 / 已暂停
        const char* playText = "编辑";
        if (ctx.play.IsPlaying()) {
            playText = "播放中";
        } else if (ctx.play.IsPaused()) {
            playText = "已暂停";
        }

        std::string left =
            std::format("fps {:.1f}  |  后端 {}  |  渲染目标 {}x{}  |  场景 {}{}  |  状态 {}  |  缩放 {:.0f}%",
                        fps, ToString(ctx.engine.api), size.width, size.height, sceneText,
                        dirtyMark, playText, ctx.sceneViewZoom * 100.0f);
        // M16.5：世界模式追加流送计数（与 WorldHost/调度器 Stats 同源）。
        if (ctx.worldHost != nullptr) {
            const gs::StreamStats& ws = ctx.worldHost->Stats();
            const int mounted = ws.stateCounts[static_cast<int>(gs::CellState::Mounted)];
            const int loading = ws.stateCounts[static_cast<int>(gs::CellState::IoInFlight)] +
                                ws.stateCounts[static_cast<int>(gs::CellState::Decoded)] +
                                ws.stateCounts[static_cast<int>(gs::CellState::Mounting)];
            const int unloading = ws.stateCounts[static_cast<int>(gs::CellState::Unloading)];
            left += std::format("  |  世界 挂载 {}/{} 加载 {} 卸载 {} 脏 {}", mounted, ws.cellCount,
                                loading, unloading,
                                static_cast<int>(ctx.worldHost->DirtyCells().size()));
            const auto terrainDirty =
                (ctx.terrainSystem != nullptr && ctx.terrainSystem->IsComponentMode())
                    ? ctx.terrainSystem->DirtyTileCount()
                    : 0;
            if (terrainDirty > 0u || ctx.terrainEdit.IsEnabled()) {
                left += std::format(" 地形脏 {}", terrainDirty);
            }
        }

        ImGui::TextUnformatted(left.c_str());

        // 右侧：有失败提示就红字显示；否则显示就绪 / 播放状态（播放中醒目提示）。
        const char* rightText = "就绪";
        ImVec4 rightColor = ImGui::GetStyleColorVec4(ImGuiCol_Text);
        if (!ctx.statusError.empty()) {
            rightText = ctx.statusError.c_str();
            rightColor = ImVec4(1.0f, 0.42f, 0.42f, 1.0f);
        } else if (ctx.play.IsPlaying()) {
            rightText = "播放中";
            rightColor = ImVec4(1.0f, 0.68f, 0.25f, 1.0f);
        } else if (ctx.play.IsPaused()) {
            rightText = "已暂停";
            rightColor = ImVec4(0.95f, 0.86f, 0.45f, 1.0f);
        } else if (ctx.terrainEdit.IsEnabled() && !ctx.terrainEdit.UnavailableReason().empty()) {
            rightText = ctx.terrainEdit.UnavailableReason().c_str();
            rightColor = ImVec4(1.0f, 0.62f, 0.25f, 1.0f);
        }

        // 右侧状态贴右对齐；窗口太窄时退化为紧跟左文本之后，避免重叠。
        const float lastX = ImGui::GetItemRectMax().x;
        const float rightWidth = ImGui::CalcTextSize(rightText).x;
        const float targetX = ImGui::GetWindowWidth() - rightWidth - 16.0f;
        const float minX = lastX - ImGui::GetWindowPos().x + 16.0f;
        ImGui::SameLine(std::max(targetX, minX));
        ImGui::PushStyleColor(ImGuiCol_Text, rightColor);
        ImGui::TextUnformatted(rightText);
        ImGui::PopStyleColor();

        ImGui::EndMenuBar();
    }
    ImGui::End();
}

} // namespace gs::editor

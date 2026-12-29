#include "editor/ui/RenderSettingsPanel.h"

#include <algorithm>
#include <format>
#include <string>

#include "imgui.h"

#include "core/Log.h"
#include "core/Profiler.h"
#include "editor/core/EditorContext.h"
#include "editor/ui/EditorLayout.h"
#include "editor/ui/SceneViewPanel.h"
#include "render/PostProcess.h"
#include "render/RenderDebug.h"
#include "render/Renderer3D.h"

namespace gs::editor {
namespace {

// 激活态高亮色（与场景视图工具栏 2D/3D 按钮一致）。
constexpr ImVec4 kActiveColor{0.86f, 0.50f, 0.14f, 1.0f};

// 一行统计：左键右值（值列从 150px 对齐，窄面板下数值列仍完整可读）。
void StatRow(const char* label, const std::string& value) {
    ImGui::TextDisabled("%s", label);
    ImGui::SameLine(150.0f);
    ImGui::TextUnformatted(value.c_str());
}

// 逐 pass 计时条：宽度 = 该段占三段合计的比例，文字直接显示毫秒数。
void TimingBar(const char* label, float ms, float totalMs) {
    const float fraction = totalMs > 0.001f ? ms / totalMs : 0.0f;
    const std::string overlay = std::format("{:.2f} ms", ms);
    ImGui::TextUnformatted(label);
    ImGui::SameLine(150.0f);
    ImGui::ProgressBar(fraction, ImVec2(-1.0f, 0.0f), overlay.c_str());
}

void Tooltip(const char* text) {
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", text);
    }
}

// ---- 调试视图段：六档单选 + 当前档位说明 ----
void DrawDebugViewSection(SceneViewPanel& sceneView) {
    ImGui::SeparatorText("调试视图");
    const gs::Renderer3DStats& stats = sceneView.Stats();
    const gs::RenderDebugView current = sceneView.GetRenderDebugView();
    const char* tooltips[gs::kRenderDebugViewCount] = {
        "正常完全受光渲染（默认路径）",
        "世界空间法线可视化（n*0.5+0.5，跳过阴影/后处理）",
        "线性视空间深度（近白远黑，按归一化距离，跳过阴影/后处理）",
        "主光 4 级联深度四象限叠加（仅 3D 视图）",
        "全部场景光源范围线框（太阳箭头 / 点光球 / 聚光锥）",
        "过绘制：关深度测试/写 + 加性混合，每片元叠 0.1（跳过后处理）",
    };
    for (gs::u32 i = 0; i < gs::kRenderDebugViewCount; ++i) {
        const auto view = static_cast<gs::RenderDebugView>(i);
        if (ImGui::RadioButton(gs::RenderDebugViewName(view), current == view)) {
            if (current != view) {
                sceneView.SetRenderDebugView(view);
                GS_LOG_INFO("渲染调试视图: {}（{}）", gs::RenderDebugViewName(view),
                            static_cast<int>(view));
            }
        }
        if (i % 3 != 2) {
            ImGui::SameLine();
        }
        // 每个单选按钮都需要独立 tooltip：循环内只对刚提交的控件判悬停。
        // 注意 SameLine 后 IsItemHovered 仍针对上一个 RadioButton。
        Tooltip(tooltips[i]);
    }
    ImGui::TextDisabled("生效档位: %s | 深度归一化 %.1f m",
                        gs::RenderDebugViewName(stats.debugView),
                        sceneView.GetDebugDepthRange());
    if (current == gs::RenderDebugView::Lit) {
        ImGui::TextDisabled("法线/深度/过绘制跳过阴影与后处理；阴影级联仅 3D 视图生效");
    }
}

// ---- 阴影段：级联距离 / 切分 / 混合带 / 调试开关 / 三项 bias ----
void DrawShadowSection(SceneViewPanel& sceneView) {
    ImGui::SeparatorText("阴影");
    gs::ShadowSettings shadow = sceneView.GetShadowSettings();

    ImGui::SetNextItemWidth(150.0f);
    ImGui::SliderFloat("级联距离##shadow", &shadow.maxDistance, 5.0f, 200.0f, "%.1f m");
    Tooltip("级联覆盖的最远视空间距离（受相机远平面钳制）；越大单级 texel 越粗，需同步加大法线/深度偏置");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110.0f);
    ImGui::SliderFloat("切分λ##shadow", &shadow.splitLambda, 0.0f, 1.0f, "%.2f");
    Tooltip("0 = 均匀切分，1 = 对数切分");

    ImGui::SetNextItemWidth(110.0f);
    ImGui::SliderFloat("混合带##shadow", &shadow.blendFraction, 0.0f, 0.5f, "%.2f");
    Tooltip("每级联尾部交叉淡出带占该级联深度跨度的比例");

    const bool debugOn = sceneView.ShadowDebugView();
    ImGui::SameLine();
    if (debugOn) {
        ImGui::PushStyleColor(ImGuiCol_Button, kActiveColor);
    }
    if (ImGui::SmallButton("Shadow 调试")) {
        sceneView.SetShadowDebugView(!debugOn);
    }
    if (debugOn) {
        ImGui::PopStyleColor();
    }
    Tooltip("3D 视图：左上/右上/左下/右下四象限显示 4 级联深度图（需太阳/聚光开启 Cast Shadow）");

    const bool cascadeOn = sceneView.CascadeDebugView();
    ImGui::SameLine();
    if (cascadeOn) {
        ImGui::PushStyleColor(ImGuiCol_Button, kActiveColor);
    }
    if (ImGui::SmallButton("级联分界带")) {
        sceneView.SetCascadeDebugView(!cascadeOn);
    }
    if (cascadeOn) {
        ImGui::PopStyleColor();
    }
    Tooltip("3D 视图：按级联平涂 红→橙→绿→蓝（尾部混合带渐变），实时显示级联覆盖范围与分界带");

    ImGui::SetNextItemWidth(94.0f);
    ImGui::SliderFloat("深度##shadow", &shadow.depthBias, 0.0f, 0.02f, "%.4f");
    Tooltip("阴影深度偏移（NDC 深度单位）；痤疮 → 调大，悬浮 → 调小");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(94.0f);
    ImGui::SliderFloat("斜率##shadow", &shadow.slopeBias, 0.0f, 0.03f, "%.4f");
    Tooltip("斜率缩放偏移：面越斜偏移越大");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(94.0f);
    ImGui::SliderFloat("法线##shadow", &shadow.normalBias, 0.0f, 0.2f, "%.3f");
    Tooltip("沿法线的世界空间偏移（抑制痤疮 / 减轻 peter-panning）");

    // 一键回到 ShadowSettings 默认值（40 m / 0.75 / 0.10 / 0.0012 / 0.0025 / 0.020）；
    // 三项 bias 被拖到 0 时给出阴影痤疮（受光面黑斑）警告。
    if (ImGui::SmallButton("恢复默认##shadow")) {
        shadow = gs::ShadowSettings{};
        GS_LOG_INFO("阴影设置已恢复默认（级联 {:.0f} m / 切分 {:.2f} / 混合带 {:.2f} / 深度 {:.4f} / 斜率 {:.4f} / 法线 {:.3f}）",
                    shadow.maxDistance, shadow.splitLambda, shadow.blendFraction,
                    shadow.depthBias, shadow.slopeBias, shadow.normalBias);
    }
    Tooltip("恢复默认：级联 40 m / 切分 0.75 / 混合带 0.10 / 深度 0.0012 / 斜率 0.0025 / 法线 0.020");
    if (shadow.depthBias <= 0.0f && shadow.slopeBias <= 0.0f && shadow.normalBias <= 0.0f) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4{0.95f, 0.70f, 0.25f, 1.0f},
                           "三项 bias 均为 0：受光面会出现阴影痤疮黑斑");
    }

    sceneView.SetShadowSettings(shadow);
}

// ---- 后处理段：总开关 / MSAA / 各效果开关与参数 ----
void DrawPostSection(SceneViewPanel& sceneView) {
    ImGui::SeparatorText("后处理");
    gs::PostChainDesc post = sceneView.GetPostChainDesc();

    const bool postOn = post.enabled;
    if (postOn) {
        ImGui::PushStyleColor(ImGuiCol_Button, kActiveColor);
    }
    if (ImGui::SmallButton(postOn ? "开##post" : "关##post")) {
        post.enabled = !postOn;
    }
    if (postOn) {
        ImGui::PopStyleColor();
    }
    Tooltip("HDR + 后处理链总开关（关 = 原 LDR 直渲染路径）");

    ImGui::SameLine();
    ImGui::SetNextItemWidth(68.0f);
    const int msaa = gs::NormalizeMsaaSamples(post.msaaSamples);
    const char* msaaLabel = msaa >= 4 ? "4x" : (msaa >= 2 ? "2x" : "1x");
    if (ImGui::BeginCombo("MSAA##post", msaaLabel)) {
        const int choices[3] = {1, 2, 4};
        for (const int samples : choices) {
            const char* label = samples == 1 ? "1x" : (samples == 2 ? "2x" : "4x");
            const bool selected = msaa == samples;
            if (ImGui::Selectable(label, selected)) {
                post.msaaSamples = samples;
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    Tooltip("HDR 场景目标多重采样档位（1x / 2x / 4x）");

    ImGui::SameLine();
    ImGui::SetNextItemWidth(104.0f);
    ImGui::SliderFloat("曝光##post", &post.tonemap.exposure, 0.05f, 8.0f, "%.2f");
    Tooltip("ACES 曝光倍数（场景含 AmbientLight 时由 AmbientLight.exposure 覆盖）");

    ImGui::Checkbox("Bloom##post", &post.bloom.enabled);
    ImGui::SameLine();
    ImGui::Checkbox("Tonemap##post", &post.tonemap.enabled);
    ImGui::SameLine();
    ImGui::Checkbox("调色##post", &post.grading.enabled);
    ImGui::SameLine();
    ImGui::Checkbox("FXAA##post", &post.fxaa.enabled);

    ImGui::SetNextItemWidth(82.0f);
    ImGui::SliderFloat("阈值##post", &post.bloom.threshold, 0.0f, 4.0f, "%.2f");
    Tooltip("Bloom 亮部阈值（HDR 线性空间，亮度 = max(r,g,b)）");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(78.0f);
    ImGui::SliderFloat("软膝##post", &post.bloom.softKnee, 0.0f, 1.0f, "%.2f");
    Tooltip("Bloom 软阈值宽度占阈值的比例（0 = 硬阈值）");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(78.0f);
    ImGui::SliderFloat("强度##post", &post.bloom.intensity, 0.0f, 2.0f, "%.2f");
    Tooltip("Bloom 合成强度（结果 = 场景 + bloom × 强度）");

    ImGui::SetNextItemWidth(232.0f);
    ImGui::DragFloat3("提升##post", &post.grading.lift.x, 0.01f, -0.5f, 0.5f, "%.2f");
    Tooltip("lift：暗部偏移（加性）");
    ImGui::SetNextItemWidth(232.0f);
    ImGui::DragFloat3("伽马##post", &post.grading.gamma.x, 0.01f, 0.1f, 4.0f, "%.2f");
    Tooltip("gamma：中间调伽马（输出 = pow(x, 1/gamma)）");
    ImGui::SetNextItemWidth(232.0f);
    ImGui::DragFloat3("增益##post", &post.grading.gain.x, 0.01f, 0.0f, 4.0f, "%.2f");
    Tooltip("gain：亮部增益（乘性）");

    ImGui::SetNextItemWidth(72.0f);
    ImGui::SliderFloat("暗角##post", &post.grading.vignetteIntensity, 0.0f, 1.0f, "%.2f");
    Tooltip("vignette 强度（0 = 关闭）");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(72.0f);
    ImGui::SliderFloat("柔度##post", &post.grading.vignetteSoftness, 0.0f, 1.0f, "%.2f");
    Tooltip("vignette 起始半径位置（越大越平缓）");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(72.0f);
    ImGui::SliderFloat("FXAA 阈值##post", &post.fxaa.edgeThreshold, 0.0f, 0.5f, "%.3f");
    Tooltip("FXAA luma 边缘阈值（对比低于该值直接输出原像素）");

    sceneView.SetPostChainDesc(post);
}

// ---- 统计段：GPU 逐 pass 计时 / 绘制计数 / 后处理与资源 ----
void DrawStatsSection(const SceneViewPanel& sceneView) {
    const gs::Renderer3DStats& stats = sceneView.Stats();

    ImGui::SeparatorText("GPU 逐 pass 计时");
    const double cpuMs = Profiler::Get().AverageFrameMs(60);
    StatRow("CPU 帧均值", std::format("{:.2f} ms（60 帧窗口）", cpuMs));
    if (!stats.gpuTimingActive) {
        ImGui::TextDisabled("GPU 计时不可用或尚未就绪（后端不支持时间戳 / 首两帧预热）");
    }
    TimingBar("阴影预通道", stats.gpuShadowMs, stats.gpuTotalMs);
    TimingBar("主场景", stats.gpuSceneMs, stats.gpuTotalMs);
    TimingBar("后处理链", stats.gpuPostMs, stats.gpuTotalMs);
    StatRow("GPU 合计", std::format("{:.2f} ms{}", stats.gpuTotalMs,
                                     stats.gpuTimingActive ? "" : "（尚未测得）"));

    ImGui::SeparatorText("绘制计数");
    StatRow("GPU draw call", std::format("{}（合批前提交 {}）", stats.drawCalls,
                                         stats.submittedDraws));
    StatRow("三角形", std::format("{}", stats.triangleCount));
    StatRow("实例化", std::format("{} 批 / {} 实例（省 {} draw）", stats.instancedDraws,
                                  stats.instancesDrawn, stats.savedDraws));
    StatRow("选光拆分", std::format("{}", stats.lightSplitBatches));
    StatRow("遮罩 / 半透明", std::format("{} / {} draw", stats.alphaTestDraws,
                                         stats.translucentDraws));
    StatRow("阴影预通道", std::format("{} draw / {} 三角形", stats.shadowDrawCalls,
                                      stats.shadowTriangles));

    ImGui::SeparatorText("后处理与资源");
    StatRow("后处理链", stats.postChainActive
                            ? std::format("开 | MSAA {}x | {} pass", stats.postMsaaSamples,
                                          stats.postPasses)
                            : std::string{"关（旧 LDR 直渲染路径）"});
    if (stats.backend == GraphicsApi::OpenGL) {
        // GL 是可变状态机，不存在可缓存的管线对象；0 条不是错误，显示为"不适用"。
        StatRow("管线缓存", std::string{"不适用（GL 状态机）"});
    } else {
        StatRow("管线缓存", std::format("{} 条（本帧逐出 {}）", stats.pipelineCacheEntries,
                                        stats.pipelineCacheEvictions));
    }
    StatRow("UBO 上传", std::format("{} B", stats.uboUploadBytes));
}

// ---- R2 验收修复：场景视图相机段（FOV / 近远裁剪面 / 轨道最远距离）----
void DrawSceneCameraSection(SceneViewPanel& sceneView) {
    ImGui::SeparatorText("场景视图相机");
    SceneCameraSettings cam = sceneView.GetSceneCameraSettings();
    bool changed = false;

    ImGui::SetNextItemWidth(150.0f);
    changed |= ImGui::SliderFloat("视场角 FOV##sceneCam", &cam.fovDegrees, 20.0f, 120.0f,
                                  "%.0f°");
    Tooltip("编辑器 3D 轨道视图的垂直视场角（不影响场景里的 Camera 组件）");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130.0f);
    changed |= ImGui::SliderFloat("近裁剪面##sceneCam", &cam.nearPlane, 0.01f, 5.0f, "%.2f m");
    Tooltip("离相机近于该距离的几何被裁剪；太小会降低深度精度");

    ImGui::SetNextItemWidth(150.0f);
    changed |= ImGui::SliderFloat("远裁剪面##sceneCam", &cam.farPlane, 50.0f, 5000.0f, "%.0f m",
                                  ImGuiSliderFlags_Logarithmic);
    Tooltip("离相机远于该距离的几何被裁剪；大尺寸地形（16×16 tile = 256 m）请调大到 600~1500");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130.0f);
    changed |= ImGui::SliderFloat("轨道最远距离##sceneCam", &cam.orbitMaxDistance, 10.0f, 2000.0f,
                                  "%.0f m", ImGuiSliderFlags_Logarithmic);
    Tooltip("滚轮拉远的上限；要完整看到 256 m 见方的大地形需 ≥ 350 m");

    if (ImGui::SmallButton("恢复默认相机参数")) {
        cam = SceneCameraSettings{};
        changed = true;
    }
    Tooltip("恢复 60° / 0.1 m / 100 m / 200 m（与历史默认一致）");
    if (changed) {
        sceneView.SetSceneCameraSettings(cam);
        GS_LOG_INFO("场景视图相机: FOV={:.0f}° near={:.2f} far={:.0f} 轨道最远={:.0f}",
                    cam.fovDegrees, cam.nearPlane, cam.farPlane, cam.orbitMaxDistance);
    }
    ImGui::TextDisabled("仅影响编辑器场景视图（轨道相机/兜底视角），不影响场景 Camera 组件");
}

} // namespace

void RenderSettingsPanel::Draw(EditorContext& ctx, SceneViewPanel& sceneView) {
    if (!ctx.showRenderSettings) {
        return;
    }

    // 默认以浮动窗口出现在主视口右上（不参与 DockBuilder 停靠）：标题栏可直接拖到任意位置
    // （包括拖出停靠区）；位置与大小由 imgui.ini 记住。
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float width = 468.0f;
    const float height = std::clamp(viewport->WorkSize.y * 0.82f, 420.0f, 820.0f);
    ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - width - 24.0f,
               viewport->WorkPos.y + 48.0f),
        ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_FirstUseEver);

    if (!ImGui::Begin(kRenderSettingsWindow, &ctx.showRenderSettings)) {
        ImGui::End();
        return;
    }

    DrawDebugViewSection(sceneView);
    DrawShadowSection(sceneView);
    DrawPostSection(sceneView);
    DrawSceneCameraSection(sceneView);
    DrawStatsSection(sceneView);

    ImGui::End();
}

} // namespace gs::editor

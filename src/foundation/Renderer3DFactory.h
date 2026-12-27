#pragma once

// 3D 渲染器的统一创建入口（与 Renderer2DFactory.h 对称，header-only）。
//
// "读 shaders/<backend>/mesh.{vert,frag}（VK 还需 .spv）→ 组 ShaderSource → CreateRenderer3D"
// 的样板集中在这里；每层各自创建**自己的** IRenderer3D 实例（渲染器有状态：
// BeginScene 清统计、记录相机矩阵，两个层共用一个会让统计和相机互相覆盖）。
//
// 失败返回 nullptr，原因已写日志；调用方只降级 3D 层，不影响 2D / 控制台 / 引擎其余部分。
//
// 分层：foundation 读文件（assets::ShaderLibrary）+ 建 GPU 资源（render），
// render 层自身仍然不读文件。

#include <array>
#include <memory>
#include <optional>

#include "assets/ShaderLibrary.h"
#include "core/Log.h"
#include "render/Renderer3D.h"
#include "render/Shader.h"

namespace gs {

// 创建使用内建 mesh 着色器的 3D 渲染器（透视相机 + 深度测试 + Lambert 光照 + 贴图）。
//
// 前置条件：渲染目标带深度附件（FramebufferDesc::depth = true），渲染前 ClearDepth()。
[[nodiscard]] inline std::unique_ptr<IRenderer3D> CreateMeshRenderer() {
    const auto source = ShaderLibrary::LoadMeshShader();
    if (!source) {
        GS_LOG_ERROR("Renderer3DFactory: 读取 mesh 着色器失败（具体缺失文件见上一行日志）");
        return nullptr;
    }

    // 实例化着色器可选：加载失败只关闭自动合批，不阻塞 3D 渲染器创建（逐物体路径仍可用）。
    const auto instanced = ShaderLibrary::LoadMeshInstancedShader();
    // 阴影通道着色器（M15.3）：缺失时只关闭阴影/调试视图，不阻塞 3D 渲染器创建。
    const auto shadowDepth = ShaderLibrary::LoadShader("shadowdepth");
    const auto shadowDebug = ShaderLibrary::LoadShader("shadowdebug");
    Renderer3DShadowShaders shadowShaders;
    shadowShaders.depth = shadowDepth ? &*shadowDepth : nullptr;
    shadowShaders.debug = shadowDebug ? &*shadowDebug : nullptr;
    if (!shadowDepth || !shadowDebug) {
        GS_LOG_WARN("Renderer3DFactory: 阴影通道着色器加载失败，阴影/调试视图关闭（其余 3D 渲染不受影响）");
    }
    // 后处理链着色器（M15.5）：post.vert 分别与 8 个 post_*.frag 配对。
    // 全部加载成功才启用链；任一缺失 → 渲染器照建、链关闭（SetPostChain 走旧 LDR 路径）。
    const std::array<const char*, 8> postFragNames = {
        "post_prefilter", "post_down",     "post_up",      "post_combine",
        "post_tonemap",   "post_grading",  "post_fxaa",    "post_present",
    };
    std::array<std::optional<ShaderSource>, 8> postSources;
    bool postComplete = true;
    for (std::size_t i = 0; i < postFragNames.size(); ++i) {
        postSources[i] = ShaderLibrary::LoadShaderPair("post", postFragNames[i]);
        if (!postSources[i]) {
            postComplete = false;
        }
    }
    Renderer3DPostShaders postShaders;
    if (postComplete) {
        postShaders.prefilter = &*postSources[0];
        postShaders.down = &*postSources[1];
        postShaders.up = &*postSources[2];
        postShaders.combine = &*postSources[3];
        postShaders.tonemap = &*postSources[4];
        postShaders.grading = &*postSources[5];
        postShaders.fxaa = &*postSources[6];
        postShaders.present = &*postSources[7];
    } else {
        GS_LOG_WARN("Renderer3DFactory: 后处理着色器不完整，HDR 后处理链关闭（3D 渲染走旧 LDR 路径）");
    }
    auto renderer = instanced ? CreateRenderer3D(*source, *instanced, shadowShaders, postShaders)
                              : [&] {
        GS_LOG_WARN("Renderer3DFactory: 实例化着色器加载失败，3D 自动合批关闭（逐物体绘制）");
        return CreateRenderer3D(*source);
    }();
    if (!renderer) {
        GS_LOG_ERROR("Renderer3DFactory: Renderer3D 创建失败（着色器编译错误见上面的日志）");
        return nullptr;
    }
    return renderer;
}

// 创建使用内建 UI 着色器（无光照、贴图×tint、alpha 混合、深度测试但不写深度）的 3D 渲染器，
// 用于把 WorldSpace UI 作为 3D 四边形绘制（E6.1）。VK 后端若无 ui.spv 会创建失败 → 3D UI 退化。
[[nodiscard]] inline std::unique_ptr<IRenderer3D> CreateUIRenderer3D() {
    const auto source = ShaderLibrary::LoadUIShader();
    if (!source) {
        GS_LOG_ERROR("Renderer3DFactory: 读取 UI 着色器失败（shaders/<backend>/ui.*）");
        return nullptr;
    }
    auto renderer = CreateRenderer3D(*source);
    if (!renderer) {
        GS_LOG_ERROR("Renderer3DFactory: UI Renderer3D 创建失败（着色器编译错误见上面的日志）");
        return nullptr;
    }
    renderer->SetAlphaBlend(true);
    renderer->SetDepthWrite(false);
    return renderer;
}

} // namespace gs

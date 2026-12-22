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

#include <memory>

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
    auto renderer = instanced ? CreateRenderer3D(*source, *instanced) : [&] {
        GS_LOG_WARN("Renderer3DFactory: 实例化着色器加载失败，3D 自动合批关闭（逐物体绘制）");
        return CreateRenderer3D(*source);
    }();
    if (!renderer) {
        GS_LOG_ERROR("Renderer3DFactory: Renderer3D 创建失败（着色器编译错误见上面的日志）");
        return nullptr;
    }
    return renderer;
}

} // namespace gs

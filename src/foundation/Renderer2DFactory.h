#pragma once

// 2D 渲染器的统一创建入口。
//
// 为什么要这个文件：
//   "读 shaders/sprite.vert + sprite.frag → 组 ShaderSource → CreateRenderer2D + 两条错误日志"
//   这段 20 行样板原本在 7 个层里各抄一遍（ConsoleLayer / GameLayer / HotReloadDemo /
//   Pong / SceneDemo / TestStress / TextDemo）。改一次着色器路径要改 7 处，
//   新加一个层要再抄一遍，而 7 份错误文案里已经有措辞不一致的。
//
// 为什么返回**新实例**而不是共享一个：
//   IRenderer2D 是有状态的——BeginScene 会丢弃尚未提交的批次，EndScene 才出 draw call，
//   Stats 每帧清零。两个层共用一个实例时，控制台的 BeginScene 会把游戏层还没提交的
//   图块全部丢掉；反过来游戏层的 EndScene 会把控制台的字按游戏相机提交，位置全错。
//   所以"每层一个实例"是隔离，不是重复。这里收拢的是**创建方式**，不是实例。
//
// 为什么是 header-only：
//   只有 25 行、无状态、无成员。单独配一个 .cpp 就要同步改 3 份工程清单
//   （EVAEngine.vcxproj / .filters / link_check 的探针），而这段代码没有值得隐藏的实现。
//   与 `framework/tilemap/Tilemap.h`、`core/Rng.h` 的处理方式一致。
//
// 分层：本文件属于 foundation，读文件（platform）与建 GPU 资源（render）都在它的允许范围内。
// render 层自身仍然不读文件——这条约定没有被破坏。

#include <memory>

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "platform/FileSystem.h"
#include "render/Renderer2D.h"
#include "render/Shader.h"

namespace eva {

// 创建使用内建 sprite 着色器的 2D 渲染器。
//
// 失败返回 nullptr，原因已写日志（读文件失败 / 着色器编译失败），
// 调用方按"没有画面"降级处理即可——不要因为渲染器建不出来就让游戏进不去，
// 那样连控制台都打不开。
[[nodiscard]] inline std::unique_ptr<IRenderer2D> CreateSpriteRenderer() {
    const auto vertexSource = FileSystem::ReadText(AssetPaths::PathOf("shaders/sprite.vert"));
    const auto fragmentSource = FileSystem::ReadText(AssetPaths::PathOf("shaders/sprite.frag"));
    if (!vertexSource || !fragmentSource) {
        EVA_LOG_ERROR("Renderer2DFactory: 读取着色器源码失败（shaders/sprite.vert | sprite.frag）");
        return nullptr;
    }

    ShaderSource source;
    source.name = "sprite";
    source.vertex = *vertexSource;
    source.fragment = *fragmentSource;

    auto renderer = CreateRenderer2D(source);
    if (!renderer) {
        EVA_LOG_ERROR("Renderer2DFactory: Renderer2D 创建失败（着色器编译错误见上面的日志）");
        return nullptr;
    }
    return renderer;
}

} // namespace eva

#pragma once

#include <cstddef>
#include <string_view>

namespace gs {

class Model;
class ResourceManager;

// ---- ModelCache -------------------------------------------------------------
// 进程级模型宿主：路径 → 已上传 GPU 的 Model（稳定指针，几何与材质表都在里面）。
//
// 为什么独立于 ResourceManager（对照 Unity 的导入器/资产分工）：
//   - ResourceManager 管"纹理 / 字体 / 着色器"这类直接上传的 GPU 资源；
//   - 模型加载 = 导入（assets::LoadModelFile，CPU）→ 共享贴图（仍走 ResourceManager，
//     内嵌贴图走 LoadTextureFromImage）→ GPU Mesh（Mesh::Create）→ 材质槽表；
//   - 它有自己的失败/缓存/生命周期规则（失败不缓存，日志去重；Clear 时机同
//     PrimitiveMeshCache，但必须先于 ResourceManager::Clear——材质贴图是借用指针）。
//
// 与 PrimitiveMeshCache 一致采用静态门面：全引擎只有一份，场景/编辑器/模板工程无需
// 层层穿参即可拿到同一份模型（相同路径只解析、上传一次）。Load 需要调用方传入
// ResourceManager&（它由 Application 持有，生命周期比 ModelCache 长）。
//
// 约定：
//   - 返回指针在 Clear() 之前稳定有效；同一路径重复 Load 返回同一指针；
//   - 加载失败返回 nullptr（不缓存，下次调用可重试），日志对同路径去重防刷屏；
//   - 模型内部的 `const Mesh*` 借用指针归 Model / ModelCache 持有，直到 Clear()；
//   - 必须在图形后端仍存活时调用 Clear()（Application::Shutdown 已包含）。
class ModelCache {
public:
    // 加载（或取已缓存）模型。path 规则同 ResourceManager：相对资源根（"models/hero.obj"）
    // 或绝对路径。旁置 `<model>.import.json` 导入设置自动生效。
    [[nodiscard]] static const Model* Load(std::string_view path, ResourceManager& resources);

    [[nodiscard]] static bool Has(std::string_view path);

    // 释放全部 GPU 模型（连同其 Mesh）。可重复调用。
    static void Clear();

    [[nodiscard]] static std::size_t Count() noexcept;
};

} // namespace gs

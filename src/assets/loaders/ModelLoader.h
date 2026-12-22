#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "assets/ModelData.h"

namespace gs {

// ---- 模型导入器接口与注册表 ---------------------------------------------------
//
// 与图形后端注册表（IGraphicsBackend / BackendRegistry）同构：
//   - 每种格式一个 IModelLoader，按扩展名认领（CanLoad）；
//   - 显式 RegisterBuiltinModelLoaders()（不放全局自注册对象，避免静态库链接裁剪）；
//   - 新增格式 = 新增 loader + 一次注册，调用方（ModelCache）零改动；
//   - 失败返回 nullopt 并写 ERROR 日志，不抛异常。
//
// 坐标系/单位约定：所有 loader 统一输出"米、Y 向上"的模型空间，位置乘 settings.scale，
// 绕序保持源文件（渲染器关闭背面剔除，绕序不影响可见性）；顶点统一转成 32 字节 MeshVertex
// （位置/法线/UV），缺 UV 填 (0,0)，非三角形图元转三角形列表，蒙皮/动画等通道忽略并告警一次。
class IModelLoader {
public:
    virtual ~IModelLoader() = default;

    IModelLoader(const IModelLoader&) = delete;
    IModelLoader& operator=(const IModelLoader&) = delete;

    [[nodiscard]] virtual const char* Name() const noexcept = 0;

    // 按扩展名（大小写不敏感）认领：.obj / .gltf / .glb。
    [[nodiscard]] virtual bool CanLoad(std::string_view absolutePath) const noexcept = 0;

    // absolutePath：已解析的模型文件绝对路径；assetsRoot：资源根目录（可为空，此时外部贴图
    // 引用只能输出绝对路径）。返回纯 CPU 的 ModelData。
    [[nodiscard]] virtual std::optional<ModelData> Load(std::string_view absolutePath,
                                                        std::string_view assetsRoot,
                                                        const ModelImportSettings& settings) = 0;

protected:
    IModelLoader() = default;
};

// 注册/清空（测试与热扩展用）。RegisterBuiltinModelLoaders 幂等。
void RegisterModelLoader(std::unique_ptr<IModelLoader> loader);
void RegisterBuiltinModelLoaders();
void ClearModelLoaders();

// 按扩展名注册的内置导入器（OBJ → glTF 2.0 / GLB，glTF 用 cgltf）。
[[nodiscard]] bool IsModelExtensionSupported(std::string_view path) noexcept;

// 读取旁置导入设置 `<absoluteModelPath>.import.json`；文件不存在/字段非法 → 默认值
// （非法字段告警一次）。路径经 FileSystem 读文本，支持中文路径。
[[nodiscard]] ModelImportSettings LoadModelImportSettings(std::string_view absoluteModelPath);

// 解析路径（相对资源根或绝对路径）→ 找注册的 loader → 返回 CPU 侧 ModelData。
// 失败返回 nullopt（原因已在日志里）。
[[nodiscard]] std::optional<ModelData> LoadModelFile(std::string_view modelPath);

// 同上，但使用调用方给定的设置（跳过旁置文件，单测/导入工具用）。
[[nodiscard]] std::optional<ModelData> LoadModelFile(std::string_view modelPath,
                                                     const ModelImportSettings& settings);

// ---- 路径工具（loader 与 ModelCache 共用，纯字符串运算，不做 IO）---------------
namespace model_util {

[[nodiscard]] bool IsAbsolutePath(std::string_view path) noexcept;

// 反斜杠 → 正斜杠，折叠 "." 与 ".." 段；保留盘符与开头的 ".."。
[[nodiscard]] std::string NormalizePath(std::string_view path);

[[nodiscard]] std::string DirectoryOf(std::string_view path);
[[nodiscard]] std::string ExtensionOf(std::string_view path);   // 小写，含点（".obj"）

// 资源根相对路径 → 资源根下的绝对路径（绝对路径原样归一化返回）。
[[nodiscard]] std::string ResolveAbsolute(std::string_view path, std::string_view assetsRoot);

// 把模型文件里的贴图引用（相对模型文件目录）解析成：落在资源根内 → 相对资源根路径；
// 否则 → 归一化的绝对路径；空引用 → 空串。
[[nodiscard]] std::string ResolveTextureReference(std::string_view modelAbsolutePath,
                                                  std::string_view assetsRoot,
                                                  std::string_view reference);

} // namespace model_util

} // namespace gs

#pragma once

#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "assets/Image.h"
#include "core/Types.h"
#include "render/Mesh.h"

namespace gs {

// ---- 模型导入设置（对齐 Unity ModelImporter 的最小字段集）--------------------
//
// 存于可选的旁置文件 `<model>.import.json`（类比 Unity 的 `.meta` 导入设置）：
//   { "scale": 1.0, "normals": "auto", "flipV": false }
// 文件不存在 / 字段缺失 → 使用这里的默认值；字段非法 → 告警并保留默认。
struct ModelImportSettings {
    enum class NormalMode : u8 {
        Auto,       // 文件有法线就用文件法线，缺失时按 60° 平滑角计算
        Calculate,  // 忽略文件法线，始终按 60° 平滑角重新计算
        None,       // 不导入也不计算：有文件法线就用，没有填常量 (0,1,0)
    };

    float scale = 1.0f;              // 位置统一缩放（法线只归一化，不受均匀缩放影响）
    NormalMode normals = NormalMode::Auto;
    bool flipV = false;              // 在格式自身 V 约定之上再翻转一次（修特殊资产用）
};

[[nodiscard]] const char* NormalModeName(ModelImportSettings::NormalMode mode) noexcept;

// 一个材质：贴图可以是外部路径（texturePath，交给 ResourceManager）或内嵌图像
// （embeddedTexture，glTF 的 GLB bufferView / data URI）。两者同时为空 = 纯色。
struct ModelMaterial {
    std::string name;
    std::string texturePath;         // 相对资源根（"models/x.png"）或绝对路径；可空
    Image embeddedTexture;           // 非空时优先于 texturePath（ModelCache 走内存上传）
    glm::vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
};

// 一个可绘制子网格：CPU 顶点/索引 + 材质下标 + 模型内局部变换。
// localTransform 已在导入期把 glTF 节点层级 / OBJ 对象变换烘焙进去（MVP 不建节点树）。
struct ModelSubMesh {
    MeshData mesh;
    u32 materialIndex = 0;
    glm::mat4 localTransform{1.0f};
};

// 导入器的纯 CPU 产物（不依赖任何 GPU 接口，可单测）。
struct ModelData {
    std::vector<ModelSubMesh> subMeshes;
    std::vector<ModelMaterial> materials;
    glm::vec3 boundsMin{0.0f};
    glm::vec3 boundsMax{0.0f};

    [[nodiscard]] bool IsValid() const noexcept { return !subMeshes.empty(); }
};

} // namespace gs

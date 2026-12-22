#pragma once

#include <memory>

#include "assets/loaders/ModelLoader.h"

namespace gs {

// glTF 2.0 / GLB 导入器（基于 cgltf 单头库，MIT）。
// 支持：三角形/三角带/三角扇 primitive、POSITION/NORMAL/TEXCOORD_0、节点世界变换烘焙、
// 基础色（baseColorFactor + baseColorTexture：外部贴图 / GLB 内嵌 / data URI）。
// 蒙皮、动画、morph target、Draco 压缩忽略（告警一次）。
[[nodiscard]] std::unique_ptr<IModelLoader> CreateGltfModelLoader();

} // namespace gs

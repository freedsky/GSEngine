#pragma once

#include <memory>

#include "assets/loaders/ModelLoader.h"

namespace gs {

// Wavefront OBJ 导入器：v / vt / vn / f（三角/多边形扇三角化，负索引）、usemtl、mtllib
// （Kd/d/Tr/map_Kd）。只取几何与基础色材质；UV 由 OBJ 的"左下原点"转成 GSEngine 的
// "左上原点"，并按 ModelImportSettings 做缩放/法线/额外 V 翻转。
[[nodiscard]] std::unique_ptr<IModelLoader> CreateObjModelLoader();

} // namespace gs

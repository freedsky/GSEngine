#pragma once

// ---- TerrainMaterialSync（地形 tile 材质 → MeshRenderer 同步）-------------------
// 唯一实现：WorldHost 旧世界地形通道（world_terrain 实体）与 TerrainSystem 组件模式
// （terrain_chunk 内部实体）共用，避免两份逐字段同步逻辑各自漂移。
//   - 4 层材质（贴图路径 / uvScale / 层数）→ MeshRenderer::texture / layerTextures /
//     layerTexturePaths / layerUvScale；tint / receiveLight 同步底色与受光开关；
//   - 地形层贴图走 ResourceManager::LoadTiledTexture（Linear/Repeat/Mipmap 平铺）；
//   - reloadNull=false 用于逐帧笔刷预览：路径未变且指针为空（加载失败）时不重复尝试，避免刷日志。

#include <string>

#include <glm/glm.hpp>

#include "core/Log.h"
#include "foundation/ResourceManager.h"
#include "foundation/Terrain/TerrainTile.h"
#include "foundation/World/WorldLayout.h"
#include "framework/MeshRenderer.h"

namespace gs {

inline void ApplyTerrainRendererMaterial(MeshRenderer& renderer, const TerrainTileData& tile,
                                         ResourceManager* resources, const CellCoord& coord,
                                         bool reloadNull) {
    const auto pathAt = [&tile](int index) -> std::string {
        return index < static_cast<int>(tile.layerCount) && index >= 0 &&
                       index < static_cast<int>(tile.layers.size())
                   ? tile.layers[static_cast<std::size_t>(index)].texturePath
                   : std::string{};
    };
    const auto scaleAt = [&tile](int index) -> float {
        return index < static_cast<int>(tile.layerCount) && index >= 0 &&
                       index < static_cast<int>(tile.layers.size())
                   ? tile.layers[static_cast<std::size_t>(index)].uvScale
                   : 1.0f;
    };
    renderer.primitive = MeshRenderer::Primitive::Terrain;
    renderer.color = tile.tint;
    renderer.receiveLight = tile.receiveLight;
    renderer.layered = tile.layerCount > 0;
    renderer.layerUvScale = glm::vec4{scaleAt(0), scaleAt(1), scaleAt(2), scaleAt(3)};

    const auto loadTexture = [resources, &coord](const std::string& path,
                                                 int layerIndex) -> const ITexture* {
        if (path.empty() || resources == nullptr) {
            return nullptr;
        }
        const ITexture* texture = resources->LoadTiledTexture(path);
        if (texture == nullptr) {
            GS_LOG_WARN("地形: tile ({},{}) 层 {} 贴图 '{}' 加载失败，按纯色/白色回退", coord.x,
                        coord.y, layerIndex, path);
        }
        return texture;
    };

    const std::string layer0Path = pathAt(0);
    if (renderer.texturePath != layer0Path) {
        renderer.texturePath = layer0Path;
        renderer.texture = loadTexture(layer0Path, 0);
    } else if (reloadNull && renderer.texture == nullptr && !layer0Path.empty()) {
        renderer.texture = loadTexture(layer0Path, 0);
    }
    for (int i = 0; i < 3; ++i) {
        const std::size_t idx = static_cast<std::size_t>(i);
        const std::string path = pathAt(i + 1);
        if (renderer.layerTexturePaths[idx] != path) {
            renderer.layerTexturePaths[idx] = path;
            renderer.layerTextures[idx] = loadTexture(path, i + 1);
        } else if (reloadNull && renderer.layerTextures[idx] == nullptr && !path.empty()) {
            renderer.layerTextures[idx] = loadTexture(path, i + 1);
        }
    }
}

} // namespace gs

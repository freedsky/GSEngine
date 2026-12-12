#include "framework/tilemap/TilemapRenderer.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

#include <glm/glm.hpp>

#include "core/Log.h"
#include "foundation/ResourceManager.h"
#include "framework/tilemap/Tileset.h"
#include "render/Camera2D.h"
#include "render/Renderer2D.h"
#include "render/Sprite.h"
#include "render/Texture.h"

namespace eva {

u8 TilemapRenderer::LayerOf(std::string_view layerName) noexcept {
    if (layerName == "ground") {
        return kLayerGround;
    }
    if (layerName == "decor") {
        return kLayerDecor;
    }
    if (layerName == "overlay" || layerName == "canopy") {
        return kLayerOverlay;
    }
    if (layerName == Tilemap::kCollisionLayer) {
        // 碰撞层不参与正常绘制（Draw 里会跳过它），这里给调试层号只是为了
        // 万一有人直接拿它当普通层画时，它压在最上面而不是混进地面。
        return kLayerDebug;
    }
    // 未知图层按 decor 处理：至少不会挡在角色前面，也不会被地面盖掉。
    return kLayerDecor;
}

bool TilemapRenderer::Bind(const Tilemap& map, ResourceManager& resources, std::string* error) {
    m_Map = nullptr;
    m_TilesetTextures.clear();
    m_LayerOrders.clear();

    const auto fail = [error](std::string reason) {
        EVA_LOG_ERROR("[tilemap] 渲染器绑定失败: {}", reason);
        if (error != nullptr) {
            *error = std::move(reason);
        }
        return false;
    };

    if (map.Empty()) {
        return fail("地图为空（宽高为 0）");
    }
    if (map.Tilesets().empty()) {
        return fail("地图没有图块集，取不到纹理");
    }

    for (const Tileset& tileset : map.Tilesets()) {
        const ITexture* texture = resources.LoadTexture(tileset.image);
        if (texture == nullptr) {
            return fail(std::format("图块集 \"{}\" 的纹理加载失败: {}", tileset.name, tileset.image));
        }

        // 尺寸校验：UV 是按 columns×rows 均分算的，图片尺寸和 JSON 声明不一致时，
        // 每个图块都会偏一点——这种"整体轻微错位"比完全画不出来更难查，所以当错误处理。
        const Extent2D expected = tileset.ImageSize();
        if (expected.width > 0 && expected.height > 0 &&
            (texture->Width() != expected.width || texture->Height() != expected.height)) {
            return fail(std::format("图块集 \"{}\" 的图片是 {}x{}，与声明的 {}x{} 不符", tileset.name,
                                    texture->Width(), texture->Height(), expected.width,
                                    expected.height));
        }

        m_TilesetTextures.push_back(texture);
    }

    m_LayerOrders.reserve(map.Layers().size());
    for (const TileLayer& layer : map.Layers()) {
        m_LayerOrders.push_back(LayerOf(layer.name));
    }

    m_Map = &map;
    EVA_LOG_INFO("[tilemap] 渲染器已绑定: 图层 {} | 图块集 {} 个纹理", map.Layers().size(),
                 m_TilesetTextures.size());
    return true;
}

const ITexture* TilemapRenderer::TextureFor(u32 gid) const {
    if (m_Map == nullptr) {
        return nullptr;
    }
    const Tileset* tileset = m_Map->TilesetOf(gid);
    if (tileset == nullptr) {
        return nullptr;
    }
    // TilesetOf 返回的是 vector 元素的地址，所以下标对应是最直接的映射。
    const auto& sets = m_Map->Tilesets();
    const usize index = static_cast<usize>(tileset - sets.data());
    if (index >= m_TilesetTextures.size()) {
        return nullptr;
    }
    return m_TilesetTextures[index];
}

usize TilemapRenderer::Draw(IRenderer2D& renderer, const Camera2D& camera) const {
    return Draw(renderer, camera, DrawOptions{});
}

usize TilemapRenderer::Draw(IRenderer2D& renderer, const Camera2D& camera,
                            const DrawOptions& options) const {
    if (!IsBound()) {
        return 0;
    }

    // 可视范围 = 相机中心 ± 半个视口 / 缩放（与 Camera2D 的矩阵约定一致）。
    const glm::vec2 center = camera.Position();
    const Extent2D viewport = camera.Viewport();
    const float zoom = (camera.Zoom() > 0.0f) ? camera.Zoom() : 1.0f;
    const float halfWidth = static_cast<float>(viewport.width) * 0.5f / zoom;
    const float halfHeight = static_cast<float>(viewport.height) * 0.5f / zoom;

    const Extent2D tileSize = m_Map->TileSize();
    const float tileW = static_cast<float>(tileSize.width);
    const float tileH = static_cast<float>(tileSize.height);
    if (tileW <= 0.0f || tileH <= 0.0f) {
        return 0;
    }

    // 格范围：上下各留一格。边界处若只取 floor，相机正好卡在格线上时会露一条缝。
    i32 minX = static_cast<i32>(std::floor((center.x - halfWidth) / tileW)) - 1;
    i32 minY = static_cast<i32>(std::floor((center.y - halfHeight) / tileH)) - 1;
    i32 maxX = static_cast<i32>(std::floor((center.x + halfWidth) / tileW)) + 1;
    i32 maxY = static_cast<i32>(std::floor((center.y + halfHeight) / tileH)) + 1;

    minX = std::max(minX, 0);
    minY = std::max(minY, 0);
    maxX = std::min(maxX, m_Map->Width() - 1);
    maxY = std::min(maxY, m_Map->Height() - 1);
    if (minX > maxX || minY > maxY) {
        return 0;  // 相机完全在地图外
    }

    usize submitted = 0;

    for (usize layerIndex = 0; layerIndex < m_Map->Layers().size(); ++layerIndex) {
        const TileLayer& layer = m_Map->Layers()[layerIndex];
        if (!layer.visible) {
            continue;
        }
        // 碰撞层只作数据。它里面的 gid 指向的通常是"隐形"图块，
        // 万一不是，画出来就会盖住地面，所以这里无条件跳过。
        if (layer.name == Tilemap::kCollisionLayer) {
            continue;
        }

        const u8 layerOrder = m_LayerOrders[layerIndex];

        for (i32 y = minY; y <= maxY; ++y) {
            for (i32 x = minX; x <= maxX; ++x) {
                const u32 gid = layer.At(x, y);
                if (gid == 0) {
                    continue;
                }
                const Tileset* tileset = m_Map->TilesetOf(gid);
                const ITexture* texture = TextureFor(gid);
                if (tileset == nullptr || texture == nullptr) {
                    continue;  // 加载期已就"找不到图块集"报过 warning
                }

                Sprite sprite;
                sprite.texture = texture;
                // position 是精灵中心：格子左上角 + 半格。
                sprite.position = {(static_cast<float>(x) + 0.5f) * tileW,
                                   (static_cast<float>(y) + 0.5f) * tileH};
                sprite.size = {tileW, tileH};
                sprite.uv = tileset->UvOf(gid);
                sprite.layer = layerOrder;
                sprite.tint.w = layer.opacity;
                renderer.DrawSprite(sprite);
                ++submitted;
            }
        }
    }

    if (options.drawCollision) {
        // 用 DrawQuad（1×1 白纹理）而不是自己造 Sprite：
        // 它与图块走同一条合批管线，只是纹理不同，多一次批切换。
        for (i32 y = minY; y <= maxY; ++y) {
            for (i32 x = minX; x <= maxX; ++x) {
                // IsBlocked 对越界返回 true，但越界的地方没有格子可画，先排除。
                if (!m_Map->InBounds(x, y) || !m_Map->IsBlocked(x, y)) {
                    continue;
                }
                renderer.DrawQuad({(static_cast<float>(x) + 0.5f) * tileW,
                                   (static_cast<float>(y) + 0.5f) * tileH},
                                  {tileW, tileH}, {1.0f, 0.15f, 0.15f, 0.28f}, kLayerDebug);
                ++submitted;
            }
        }
    }

    return submitted;
}

} // namespace eva

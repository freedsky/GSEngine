#pragma once

#include <string>
#include <vector>

#include "core/Types.h"
#include "framework/tilemap/Tilemap.h"

namespace eva {

class ITexture;
class IRenderer2D;
class Camera2D;
class ResourceManager;

// 把 Tilemap 画到 IRenderer2D 上。
//
// 为什么走 DrawSprite 而不是"每层烘焙一个 VBO"（这是 M6.2 里被推翻的方案）：
//   20×15 是 300 个 quad，SpriteBatch 合批后只有 1–2 个 draw call，性能上完全够；
//   而 VBO 需要 framework 层直接调 GL，等于把 render 层的抽象捅穿。
//   真出现瓶颈时改这一个类即可，调用方不用动。
//
// 与 Tilemap 的分界：Tilemap 只描述数据，本类只负责"翻译成 Sprite"，
// 两者都不持有纹理（纹理由 ResourceManager 拥有）。
class TilemapRenderer {
public:
    // 排序键里的 layer 取值。角色固定用 kLayerCharacter，
    // 大于它的图层会盖住角色（树冠、屋檐），这正是"走到树下被遮住"的实现方式。
    static constexpr u8 kLayerGround = 1;
    static constexpr u8 kLayerDecor = 2;
    static constexpr u8 kLayerCharacter = 3;
    static constexpr u8 kLayerOverlay = 4;
    // 调试层压在最上面：任何正式内容都不该用到 200 以上。
    static constexpr u8 kLayerDebug = 200;

    // 图层名 → layer。名字写死是刻意的（与 Tilemap::kCollisionLayer 同理）：
    // 可配置意味着同一张图在不同地图里层序不同，而错误表现是"树冠盖不住人"。
    // 未知图层按 decor 处理（至少不会挡住角色或钻到地面下面）。
    [[nodiscard]] static u8 LayerOf(std::string_view layerName) noexcept;

    // 绑定地图与纹理。成功返回 true；失败时 error（若有）写明原因，对象保持未绑定状态。
    // map 必须比本对象活得久（这里只存指针）。
    [[nodiscard]] bool Bind(const Tilemap& map, ResourceManager& resources,
                            std::string* error = nullptr);

    [[nodiscard]] bool IsBound() const noexcept { return m_Map != nullptr; }

    struct DrawOptions {
        // F3 调试：把碰撞格画成半透明红块。默认关，否则每帧多提交一层 quad。
        bool drawCollision = false;
    };

    // 提交本帧的图块。返回提交的 Sprite 数量（含调试块），供 HUD 统计。
    // 只画与相机相交的格子——全画 300 个也不算慢，但地图一大就没边了。
    //
    // 这里用两个重载而不是 `const DrawOptions& = {}`：嵌套结构体的默认成员初始化器
    // 在外层类还没定义完时不可用，clang 会报 "default member initializer needed
    // within definition of enclosing class"，MSVC 却放行——同一个文件在两个编译器下
    // 一个能编一个不能，靠 MSVC 单测是发现不了的。
    [[nodiscard]] usize Draw(IRenderer2D& renderer, const Camera2D& camera) const;
    [[nodiscard]] usize Draw(IRenderer2D& renderer, const Camera2D& camera,
                             const DrawOptions& options) const;

private:
    // gid 所属图块集对应的纹理；没有则 nullptr。
    [[nodiscard]] const ITexture* TextureFor(u32 gid) const;

    const Tilemap* m_Map = nullptr;
    // 与 m_Map->Tilesets() 同序一一对应。用 vector 而不是 map：
    // TilesetOf 返回的是 vector 里的地址，用下标对应最不容易错。
    std::vector<const ITexture*> m_TilesetTextures;
    // 每层的 layer 号，避免每帧按名字查字符串。
    std::vector<u8> m_LayerOrders;
};

} // namespace eva

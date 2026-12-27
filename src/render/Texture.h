#pragma once

#include <memory>

#include "core/Types.h"

namespace gs {

struct Image;

// 纹理过滤：像素游戏默认最近邻，放大不糊。
enum class TextureFilter : u8 {
    Nearest,
    Linear,
    // 缩小线性、放大最近邻：位图字体图集随 UI 缩放时，缩小不丢笔画，放大保持清晰。
    LinearMinify,
};

// 环绕方式：2D 精灵通常用 ClampToEdge，避免边缘采样到另一侧的颜色。
enum class TextureWrap : u8 {
    Repeat,
    ClampToEdge,
};

// 纹理内部格式（M15.0）：阴影/后处理/HDR 目标需要非 RGBA8 存储。
//   RGBA8    — 旧路径默认（sRGB 时建 SRGB8_ALPHA8）
//   RGBA16F  — HDR 颜色目标
//   R16F     — 单通道半浮点（bloom/后处理中间目标）
//   Depth32F — 深度纹理（配合 compare 采样做硬件 PCF）
enum class TextureFormat : u8 {
    RGBA8,
    RGBA16F,
    R16F,
    Depth32F,
};

struct TextureDesc {
    // 0 表示使用 Image 的尺寸。
    // 非 0 时必须与 Image 一致（M1 只支持整图上传）；
    // 将来渲染目标会走另一条创建路径。
    int width = 0;
    int height = 0;

    TextureFilter filter = TextureFilter::Nearest;
    TextureWrap wrap = TextureWrap::ClampToEdge;
    bool mipmap = false;
    bool sRGB = false;   // 2D 像素图默认不走 sRGB，避免颜色变灰

    // M15.0 扩展（旧默认值 = RGBA8 单层非 compare，与 M14 路径逐项一致）。
    TextureFormat format = TextureFormat::RGBA8;
    int layers = 1;       // >1 创建 TEXTURE_2D_ARRAY（层数 1..256）
    bool compare = false; // 深度比较采样（sampler2DShadow；仅 Depth32F 有意义）
};

// GPU 纹理接口。上层只依赖它，不认识 GLuint。
//
// 用 shared_ptr 而不是 unique_ptr：同一张纹理会被多个精灵/图集共享，
// 引用计数比手写生命周期管理更安全。
class ITexture {
public:
    virtual ~ITexture() = default;

    ITexture(const ITexture&) = delete;
    ITexture& operator=(const ITexture&) = delete;

    // 绑定到指定纹理单元（0..15，取决于 GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS）。
    // 只改 GL 状态，不改对象，因此是 const。
    virtual void Bind(u32 slot) const = 0;

    [[nodiscard]] virtual int Width() const noexcept = 0;
    [[nodiscard]] virtual int Height() const noexcept = 0;
    [[nodiscard]] virtual bool IsValid() const noexcept = 0;
    [[nodiscard]] virtual int Layers() const noexcept { return 1; }
    [[nodiscard]] virtual TextureFormat Format() const noexcept { return TextureFormat::RGBA8; }

    // 图形后端的原生纹理标识（OpenGL：GLuint 纹理名；Vulkan：当前返回 0，编辑器
    // 的 Vulkan 对接留到 M5）。只给需要直接与图形 API 打交道的集成层用
    // （例如把帧缓冲颜色附件贴进 ImGui），上层逻辑不应依赖它。
    // 0 表示当前后端不支持或对象无效。不要把它当资源 ID 长期缓存。
    [[nodiscard]] virtual u64 NativeId() const noexcept { return 0; }

    // ---- 原地更新（M5.4 热重载）----
    // 用新像素覆盖同一张纹理。**对象地址与 GPU 纹理名都不变**，
    // 所以所有持有 `const ITexture*` 的 Sprite / 图集继续有效——
    // 这正是 ADR-09「资源由 ResourceManager 持有、上层只借稳定指针」的收益：
    // 热重载不需要让任何引用失效，也不需要加一层间接。
    //
    // 尺寸相同走 glTexSubImage2D（只传像素，快）；
    // 尺寸变了走 glTexImage2D 重建存储（对象与指针仍然稳定）。
    //
    // 失败时**保留旧内容**并返回 false：编辑器保存到一半的图不该把纹理变成空白。
    // 只接受 4 通道（与 CreateTexture 一致），其他通道数直接拒绝。
    virtual bool Upload(const Image& image) = 0;

protected:
    ITexture() = default;
};

// 把 CPU 侧的 Image 上传为 GPU 纹理。
// Image 可以是临时对象：函数返回后不再持有它。
// 失败返回 nullptr；原因由实现写入日志。
[[nodiscard]] std::shared_ptr<ITexture> CreateTexture(const Image& image,
                                                      const TextureDesc& desc = {});

// 创建无 CPU 初始数据的纹理（M15.0）：用于阴影图/HDR 中间目标/数组纹理。
// width/height 必须 > 0；desc.width/height 被忽略（以参数为准）。
// 支持 RGBA8 / RGBA16F / R16F / Depth32F、layers>=1（数组）、compare（深度比较）。
[[nodiscard]] std::shared_ptr<ITexture> CreateEmptyTexture(int width, int height,
                                                           const TextureDesc& desc = {});

} // namespace gs

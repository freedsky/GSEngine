#pragma once

#include <memory>

#include "core/Types.h"
#include "render/Texture.h"

namespace eva {

class ITexture;

// 离屏渲染目标的描述。
//
// 故意**没有** depth attachment 字段：M2 是纯 2D，用不到深度缓冲；
// 加一个"永远被忽略"的字段，只会让人以为写了 true 就有效果。
// 3D 真正需要时再一起加深度纹理、深度测试状态与对应的完整性检查。
struct FramebufferDesc {
    int width = 320;
    int height = 240;

    // 采样方式：像素游戏必须是 Nearest，否则放大后出现灰边。
    // 这里同时决定 FBO 纹理的过滤参数——双保险的第一道。
    TextureFilter filter = TextureFilter::Nearest;

    // 颜色附件的内部格式是否走 sRGB。2D 管线默认关（与 TextureDesc 一致）。
    bool sRGB = false;
};

// 离屏渲染目标接口。上层只依赖它，不认识 GLuint。
//
// 典型用法（由 Application 编排）：
//   fb->Bind();
//   device.SetViewport({fb->Width(), fb->Height()});
//   ... 所有 Layer 在这里渲染 ...
//   fb->Unbind();
//   presenter->Present(*fb->ColorAttachment(), window.Size());
class IFramebuffer {
public:
    virtual ~IFramebuffer() = default;

    IFramebuffer(const IFramebuffer&) = delete;
    IFramebuffer& operator=(const IFramebuffer&) = delete;

    // 绑定为当前渲染目标 / 恢复默认帧缓冲（0）。
    virtual void Bind() const = 0;
    virtual void Unbind() const = 0;

    // 改变尺寸（窗口变化时不需要，虚拟分辨率一般不跟随窗口）。
    // 返回 false 表示重建失败，此时原有内容不可用。
    virtual bool Resize(int width, int height) = 0;

    // 颜色附件，用于呈现（Present）或作为纹理采样。
    // 返回的指针由 Framebuffer 拥有，生命周期与它相同。
    [[nodiscard]] virtual const ITexture* ColorAttachment() const = 0;

    [[nodiscard]] virtual int Width() const noexcept = 0;
    [[nodiscard]] virtual int Height() const noexcept = 0;
    [[nodiscard]] virtual bool IsValid() const noexcept = 0;

protected:
    IFramebuffer() = default;
};

// 创建离屏目标。失败返回 nullptr（原因写入日志：尺寸非法、FBO 不完整等）。
[[nodiscard]] std::unique_ptr<IFramebuffer> CreateFramebuffer(
    const FramebufferDesc& desc = {});

} // namespace eva

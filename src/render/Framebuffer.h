#pragma once

#include <memory>
#include <vector>

#include "core/Types.h"
#include "render/Texture.h"

namespace gs {

class ITexture;

// 离屏渲染目标的描述。
//
// depth 默认 false：2D 不需要深度缓冲，保持 M2–M6 的单颜色附件行为不变。
// 3D 渲染需要 depth = true（带深度附件），并在渲染前调用 IFramebuffer::ClearDepth()。
// 只影响离屏目标；Vulkan 的交换链默认 pass（直接渲染到窗口）仍然只有颜色附件。
struct FramebufferDesc {
    int width = 320;
    int height = 240;

    // 采样方式：像素游戏必须是 Nearest，否则放大后出现灰边。
    // 这里同时决定 FBO 纹理的过滤参数——双保险的第一道。
    TextureFilter filter = TextureFilter::Nearest;

    // 颜色附件的内部格式是否走 sRGB。2D 管线默认关（与 TextureDesc 一致）。
    bool sRGB = false;

    // 是否附带深度附件（GL：GL_DEPTH_COMPONENT24 renderbuffer；VK：D32_SFLOAT 图像）。
    // 默认 false：不分配深度存储；true 时可 ClearDepth() 并开启深度测试做 3D 遮挡。
    bool depth = false;

    // M15.0：颜色附件格式。RGBA8 = 旧路径；RGBA16F = HDR 目标（需 depth 时照常叠加）。
    // 只支持 RGBA8 / RGBA16F，其他值创建失败并报错。
    TextureFormat colorFormat = TextureFormat::RGBA8;

    // M15.0：深度附件升级为可采样纹理（glTexImage2D / VkImage SAMPLED 用途 + 只读布局），
    // 供阴影/深度后处理采样；需同时 depth=true。false 时维持 renderbuffer/不可采样图像。
    bool depthSampleable = false;

    // 编辑器/预览用：颜色附件在离屏 pass 结束时转为 SHADER_READ_ONLY，供 ImGui 采样。
    // GL 后端忽略此标志；VK 后端据此选择 finalLayout 与 SAMPLED 用途。
    bool sampleable = false;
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

    // 深度附件纹理视图（M15.0；仅 depthSampleable=true 时非空，由 Framebuffer 拥有）。
    [[nodiscard]] virtual const ITexture* DepthAttachment() const noexcept { return nullptr; }

    // 把深度附件清到 1.0（远平面值），不触碰颜色附件。
    // 约定调用顺序：Bind() → device.Clear()（颜色）→ ClearDepth() → 3D 绘制 → 2D 绘制。
    // 没有深度附件（depth=false）或不在帧内时是无操作。
    // 不要把它合并进 device.Clear()：那会改变 2D 路径的既有清屏语义。
    virtual void ClearDepth() const = 0;

    // 是否带深度附件（depth=true 创建成功时为 true）。
    [[nodiscard]] virtual bool HasDepth() const noexcept = 0;

    // M16.0：把颜色附件回读为 RGBA8 像素（行优先、自顶向下，尺寸 = Width()×Height()×4）。
    // 供离屏帧哈希（--rendercheck）用：GL = glReadPixels（读后翻行序）；VK = 图像拷到
    // host-visible staging buffer 并等待完成。不支持回读的实现返回 false（out 不改）。
    [[nodiscard]] virtual bool ReadPixels(std::vector<u8>& out) const {
        (void)out;
        return false;
    }

    [[nodiscard]] virtual int Width() const noexcept = 0;
    [[nodiscard]] virtual int Height() const noexcept = 0;
    [[nodiscard]] virtual bool IsValid() const noexcept = 0;

protected:
    IFramebuffer() = default;
};

// 创建离屏目标。失败返回 nullptr（原因写入日志：尺寸非法、FBO 不完整等）。
[[nodiscard]] std::unique_ptr<IFramebuffer> CreateFramebuffer(
    const FramebufferDesc& desc = {});

} // namespace gs

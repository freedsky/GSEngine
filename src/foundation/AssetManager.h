#pragma once

#include <cstddef>
#include <string_view>

#include "foundation/AssetRegistry.h"

namespace gs {

class ResourceManager;

// ---- AssetManager（T2-B+ 门面）---------------------------------------------
// 把"引用计数账本"(AssetRegistry) 与"GPU 资源宿主"(ResourceManager) 接起来：
//   - AcquireTexture：AddRef + 首次加载（把状态推进到 Ready/Failed），返回 RAII 句柄；
//   - CollectGarbage：回收 refCount==0 且 Ready 的资产，并真实从 ResourceManager 卸载纹理。
// 线程模型沿用引擎约定：加载/卸载均在主线程（单设备单线程）。异步解码见后续独立组件。
class AssetManager {
public:
    explicit AssetManager(ResourceManager& resources) : m_Resources(resources) {}

    AssetManager(const AssetManager&) = delete;
    AssetManager& operator=(const AssetManager&) = delete;

    // 获取纹理引用：返回的句柄析构即 Release。路径为空返回无效句柄。
    [[nodiscard]] AssetHandle AcquireTexture(std::string_view path);

    // 回收无人引用的资产并真实卸载 GPU 纹理；返回回收的资产数量。
    std::size_t CollectGarbage();

    [[nodiscard]] AssetRegistry& Registry() noexcept { return m_Registry; }
    [[nodiscard]] const AssetRegistry& Registry() const noexcept { return m_Registry; }

private:
    ResourceManager& m_Resources;
    AssetRegistry m_Registry;
};

} // namespace gs

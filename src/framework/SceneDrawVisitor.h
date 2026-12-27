#pragma once

#include <glm/glm.hpp>

#include "core/Types.h"
#include "render/Material.h"
#include "render/Sprite.h"

namespace gs {

class Mesh;
class ITexture;

// ---- MeshDrawItem -----------------------------------------------------------
// 场景收集出的一个 3D 网格绘制请求（纯数据，不含任何渲染器接口）。
//
// 生命周期约定与 Sprite 完全一致：
//   - mesh / texture 都是**非拥有指针**——mesh 归 PrimitiveMeshCache（或宿主网格缓存）持有，
//     texture 归 ResourceManager 持有；本结构只是临时请求，不参与它们的生命周期；
//   - model = 实体世界矩阵 × Scale(size)，含父链变换与实体旋转/缩放；
//   - order 是实体创建序（Entity::order），供实现方决定提交/排序策略（不参与深度测试）。
struct MeshDrawItem {
    const Mesh* mesh = nullptr;
    glm::mat4 model{1.0f};
    const ITexture* texture = nullptr;
    glm::vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    u32 order = 0;
    bool receiveLight = true;   // M15.1.4：false = 无光照（tint 原色）
    // M15.4：材质（管线状态 + alpha test）。默认不透明材质，旧消费方不读它即可保持原行为；
    // 宿主要分流三队列时按 ClassifyQueue(item.material) 分桶（opaque / alphaTest / translucent）。
    MaterialDesc material{};
};

// ---- ISceneDrawVisitor ------------------------------------------------------
// Scene 与渲染器之间的唯一协议（M8.2 收口）：
//   Scene 只回答「谁要画、在世界哪、带什么参数」——遍历实体，按组件类型分发到
//   VisitSprite / VisitMesh；**分遍（3D 段/2D 段/UI 段）、BeginScene/EndScene 配对、
//   绘制顺序全部归宿主实现**。
//
// 本头文件只依赖 render 层的**数据类型**（Sprite.h / Mesh.h 前向声明），
// 不出现 IRenderer2D / IRenderer3D 字样——framework 不再绑定渲染器接口。
class ISceneDrawVisitor {
public:
    virtual ~ISceneDrawVisitor() = default;

    ISceneDrawVisitor(const ISceneDrawVisitor&) = delete;
    ISceneDrawVisitor& operator=(const ISceneDrawVisitor&) = delete;

    // 一个带 SpriteRenderer 的实体（2D 精灵，世界坐标位置/旋转/尺寸已由 Scene 解析好）。
    virtual void VisitSprite(const Sprite& sprite) = 0;

    // 一个带 MeshRenderer 的实体（3D 网格；尺寸缩放已并入 model 矩阵）。
    virtual void VisitMesh(const MeshDrawItem& item) = 0;

protected:
    ISceneDrawVisitor() = default;
};

} // namespace gs

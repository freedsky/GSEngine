#pragma once

#include <string_view>

namespace gs {
class Entity;
class ResourceManager;
class Scene;
}

namespace gs::editor {

// 「路径 → 运行时资源指针」的唯一入口。
//
// SceneSerializer 只保存路径字段（SpriteRenderer/UIImage/UIRoot 的 texturePath、
// UIText 的 fontPath），不碰 GPU 资源；从文件加载的场景或撤销/重做后，这些指针
// 必须经这里统一回填。打开/重载场景调用 Bind 全量遍历，播放停止回滚快照、
// Inspector 改路径、创建/撤销后调用 BindEntity，避免"路径→指针"解析散落多处。
class SceneTextureBinder {
public:
    // 遍历全部实体：texturePath/fontPath 非空 → 加载并回填对应指针；
    // 路径为空 → 指针置 nullptr；加载失败 → nullptr + WARN。
    // 本函数只在打开/变更时调用，不在每帧热路径上，失败日志不会刷屏。
    static void Bind(gs::Scene& scene, gs::ResourceManager& resources);

    // 只回填单个实体（Inspector 改路径 / 撤销重做 / 创建 UI 实体时用）。
    static void BindEntity(gs::Entity& entity, gs::ResourceManager& resources);

    // 修改该类型组件的字段后是否需要重新回填运行时资源指针
    // （SpriteRenderer / MeshRenderer / UIImage / UIText / UIRoot 的路径、图元或主题字段）。
    [[nodiscard]] static bool NeedsRebind(std::string_view typeName) noexcept;
};

} // namespace gs::editor

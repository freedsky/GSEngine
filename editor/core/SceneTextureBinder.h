#pragma once

namespace gs {
class Entity;
class ResourceManager;
class Scene;
}

namespace gs::editor {

// 「路径 → 纹理指针」的唯一入口。
//
// 从文件加载的场景里 SpriteRenderer::texture 恒为 nullptr（SceneSerializer 只保留
// texturePath，不碰 GPU 资源），Scene::Render 会把它们画成纯色块。打开/重载场景后
// 必须调用这里统一回填；播放停止回滚快照、Inspector 改 texturePath 后也走同一函数，
// 避免"路径→指针"的解析散落三处、互相不一致。
class SceneTextureBinder {
public:
    // 遍历全部实体：texturePath 非空 → resources.LoadTexture 回填 texture；
    // 路径为空 → texture 置 nullptr（纯色块）；加载失败 → nullptr + WARN。
    // 本函数只在打开/变更时调用，不在每帧热路径上，失败日志不会刷屏。
    static void Bind(gs::Scene& scene, gs::ResourceManager& resources);

    // 只回填单个实体（Inspector 改 texturePath / 撤销重做 SpriteRenderer 字段时用）。
    static void BindEntity(gs::Entity& entity, gs::ResourceManager& resources);
};

} // namespace gs::editor

#pragma once

#include <memory>
#include <string>

namespace gs {
class ResourceManager;
class Scene;
}

namespace gs::editor {

// 当前编辑场景的持有者与文件链路（M3：可写——保存 / 另存为 / 新建 / 打开 / 重载）。
//
// 场景对象只创建一次、之后原地 Load/Clear：
//   - `scene` 指针全程稳定（EditorContext::scene 与面板缓存它不会失效）；
//   - 打开失败时 SceneSerializer::Load 的既有保证（失败不动 out）让当前场景
//     原样保留，路径 / 代次也一概不变；
//   - 另存为失败同样不动路径与场景（写盘成功后才切换）。
//
// Dirty（未保存修改）不在这里：由 UndoStack::Revision 与存档点比较得出
// （见 EditorContext::IsDirty），这个服务只负责文件 IO 与路径状态。
class SceneFileService {
public:
    SceneFileService();
    ~SceneFileService();

    SceneFileService(const SceneFileService&) = delete;
    SceneFileService& operator=(const SceneFileService&) = delete;

    [[nodiscard]] gs::Scene& Scene() noexcept;
    [[nodiscard]] const gs::Scene& Scene() const noexcept;

    // 当前场景路径（相对 assets/ 的 `/` 形式，或绝对路径；新建的空场景为空串）。
    [[nodiscard]] const std::string& Path() const noexcept { return m_Path; }
    [[nodiscard]] bool HasPath() const noexcept { return !m_Path.empty(); }

    // 场景「代次」：每次成功打开/新建 +1。场景视图据此知道自己该重置视角，
    // 面板之间无需互相通知。保存 / 另存为不改变代次（场景对象没换）。
    [[nodiscard]] unsigned long long LoadSerial() const noexcept { return m_LoadSerial; }

    // ---- 路径工具（另存为模态框与操作层共用同一套规则）----

    // 把用户输入规范化为场景路径：
    //   - 去除首尾空白、反斜杠统一成 `/`；
    //   - 纯文件名（不含 `/`）→ 放进 `scenes/` 下（例："foo" → "scenes/foo.scene"）；
    //   - 含 `/` 的相对路径按相对 assets/ 原样处理（例："scenes/foo"）；
    //   - 绝对路径（`X:/...` 或 `/...`）原样保留；
    //   - 未以 `.scene` 结尾的自动补后缀。输入为空返回空串。
    [[nodiscard]] static std::string NormalizeScenePath(const std::string& rawInput);

    // 把场景路径解析成可写盘的文件系统路径（相对 assets/ 的路径经 AssetPaths::PathOf）。
    // 资源根不可用时返回空串。
    [[nodiscard]] static std::string ResolveScenePath(const std::string& path);

    // ---- 操作 ----

    // 新建空场景（仅内存，不写磁盘）。成功返回 true。
    // 不碰选中 / 撤销栈 —— 那是 EditorActions::NewScene 的职责。
    bool New();

    // 打开场景。path 可以是相对 assets/ 的路径（如 "scenes/demo.scene"）或绝对路径。
    // resources 可空（无窗口单测：跳过纹理回填）。
    // 失败返回 false，当前场景 / 路径 / 代次全部保持不变（错误已写日志）。
    bool Open(const std::string& path, gs::ResourceManager* resources);

    // 重新加载当前路径（没有路径时返回 false）。失败同样保持原场景。
    bool Reload(gs::ResourceManager* resources);

    // 首次启动：优先打开 preferred（--open）；否则打开 assets/scenes/ 下按名排序的
    // 第一个 .scene；都没有 → 新建空场景。返回是否打开了文件场景。
    bool OpenInitial(const std::string& preferred, gs::ResourceManager* resources);

    // 保存到当前路径。没有路径 / 写盘失败返回 false（错误已写日志，当前路径不变）。
    // 写前先 FlushPendingDestroy，防止"已删除但未兑现"的实体被存进文件。
    bool Save();

    // 另存为：rawInput 按 NormalizeScenePath 规则规范化。写盘成功后才切换当前路径
    // 与场景显示名；失败保持原路径与原场景。返回是否成功。
    bool SaveAs(const std::string& rawInput);

private:
    std::unique_ptr<gs::Scene> m_Scene;
    std::string m_Path;
    unsigned long long m_LoadSerial = 0;
};

} // namespace gs::editor

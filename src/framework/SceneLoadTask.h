#pragma once

#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/SlotMap.h" // Handle（= EntityId）

namespace gs {

class Scene;
class ResourceManager;
class AssetManifest;

// ---- SceneLoadTask（T2-C+ 异步场景加载 + 分帧绑定）--------------------------
// 后台线程用 SceneSerializer 解析场景文件（纯 CPU，不碰 GPU）；主线程 Poll() 查完成、
// 取到场景后可用 EnableBinding + Tick() **按实体预算分帧**回填资源（避免一帧内绑定过多
// 造成卡顿），Progress() 给出解析+绑定的整体进度。最后主线程 TakeScene() 入栈。
//
// 线程模型：仅后台做反序列化（Log 已加锁、类型注册表只读）；GPU 相关与绑定均在主线程。
class SceneLoadTask {
public:
    enum class State {
        Idle,
        Loading,
        Ready,
        Failed,
        Cancelled,
    };

    SceneLoadTask(std::string name, std::string path);
    ~SceneLoadTask();

    SceneLoadTask(const SceneLoadTask&) = delete;
    SceneLoadTask& operator=(const SceneLoadTask&) = delete;

    void Start();  // 启动后台解析（仅 Idle 生效）
    void Cancel(); // 请求取消（尽力而为）

    [[nodiscard]] bool Poll(); // 解析是否已结束（Ready/Failed/Cancelled）
    [[nodiscard]] State GetState() const;
    // 整体进度：Idle=0、Loading=0.2、Failed/Cancelled=1、Ready 未开绑定=1、
    // Ready 且分帧绑定中=0.5 + 0.5*已绑定/总数。
    [[nodiscard]] float Progress() const;

    [[nodiscard]] std::unique_ptr<Scene> TakeScene(); // 仅 Ready 时返回

    // ---- 分帧资源绑定（主线程）----
    void EnableBinding(ResourceManager& resources, const AssetManifest* manifest = nullptr);
    void SetTickBudget(std::size_t entitiesPerTick) noexcept;
    // 主线程每帧调用：解析完成后按 budget 推进绑定；全部完成（或无需绑定/失败）返回 true。
    [[nodiscard]] bool Tick();

    [[nodiscard]] const std::string& Name() const noexcept { return m_Name; }
    [[nodiscard]] const std::string& Path() const noexcept { return m_Path; }

private:
    void Run();

    std::string m_Name;
    std::string m_Path;
    std::thread m_Thread;
    mutable std::mutex m_Mutex;
    State m_State = State::Idle;
    bool m_WorkerDone = false;
    bool m_Ok = false;
    bool m_Cancel = false;
    std::unique_ptr<Scene> m_Scene;

    // 分帧绑定
    ResourceManager* m_BindResources = nullptr;
    const AssetManifest* m_BindManifest = nullptr;
    bool m_BindingEnabled = false;
    bool m_BindInitDone = false;
    bool m_Bound = false;
    std::size_t m_TickBudget = 256;
    std::vector<Handle> m_BindIds;
    std::size_t m_BindCursor = 0;
};

} // namespace gs

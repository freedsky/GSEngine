#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace gs {

class Scene;

// ---- SceneLoadTask（T2-C+ 异步场景加载）-------------------------------------
// 在**后台线程**用 SceneSerializer 解析场景文件（纯 CPU：建实体/组件，不碰 GPU），
// 主线程通过 Poll() 查询完成、TakeScene() 取走结果，再自行做资源回填(BindSceneResources)
// 与入栈(SceneManager::Push/PushAdditive)。这样避免大场景在渲染帧内一次性解析造成卡顿。
//
// 线程模型：仅后台做反序列化（Log 已加锁、类型注册表只读）；GPU 相关一律留在主线程。
// 取消为"尽力而为"：开始后无法中断已在进行的解析，完成后按 Cancel 丢弃结果。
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

    // 启动后台解析（幂等：仅 Idle 状态生效）。
    void Start();
    // 请求取消（尽力而为）。
    void Cancel();
    // 主线程轮询：已结束（Ready/Failed/Cancelled）返回 true。
    [[nodiscard]] bool Poll();
    [[nodiscard]] State GetState() const;
    // 粗粒度进度：Idle=0、Loading=0.5、其它=1。
    [[nodiscard]] float Progress() const;

    // 仅 Ready 时返回场景（转移所有权，之后为空）。
    [[nodiscard]] std::unique_ptr<Scene> TakeScene();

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
};

} // namespace gs

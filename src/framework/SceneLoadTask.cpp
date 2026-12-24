#include "framework/SceneLoadTask.h"

#include <algorithm>
#include <utility>

#include "core/Log.h"
#include "framework/ResourceBinder.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"

namespace gs {

SceneLoadTask::SceneLoadTask(std::string name, std::string path)
    : m_Name(std::move(name)), m_Path(std::move(path)) {}

SceneLoadTask::~SceneLoadTask() {
    if (m_Thread.joinable()) {
        m_Thread.join();
    }
}

void SceneLoadTask::Start() {
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_State != State::Idle) {
            return;
        }
        m_State = State::Loading;
    }
    SceneSerializer::RegisterBuiltinComponents();
    m_Thread = std::thread([this]() { Run(); });
}

void SceneLoadTask::Run() {
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Cancel) {
            m_State = State::Cancelled;
            m_WorkerDone = true;
            return;
        }
    }

    auto scene = std::make_unique<Scene>(m_Name);
    const bool ok = SceneSerializer::Load(*scene, m_Path);

    std::lock_guard<std::mutex> lock(m_Mutex);
    if (m_Cancel) {
        m_State = State::Cancelled;
        m_WorkerDone = true;
        return;
    }
    m_Ok = ok;
    m_Scene = std::move(scene);
    m_WorkerDone = true;
    m_State = ok ? State::Ready : State::Failed;
    if (!ok) {
        GS_LOG_WARN("SceneLoadTask: 场景 '{}' 解析失败（{}）", m_Name, m_Path);
    }
}

void SceneLoadTask::Cancel() {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Cancel = true;
    if (m_State == State::Idle) {
        m_State = State::Cancelled;
        m_WorkerDone = true;
    }
}

bool SceneLoadTask::Poll() {
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_WorkerDone || m_State == State::Cancelled;
}

SceneLoadTask::State SceneLoadTask::GetState() const {
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_State;
}

float SceneLoadTask::Progress() const {
    std::lock_guard<std::mutex> lock(m_Mutex);
    switch (m_State) {
        case State::Idle:
            return 0.0f;
        case State::Loading:
            return 0.2f;
        case State::Failed:
        case State::Cancelled:
            return 1.0f;
        case State::Ready:
            if (!m_BindingEnabled || m_Bound) {
                return 1.0f;
            }
            if (m_BindIds.empty()) {
                return 0.5f; // 解析完成、绑定尚未开始
            }
            return 0.5f + 0.5f * (static_cast<float>(m_BindCursor) /
                                  static_cast<float>(m_BindIds.size()));
    }
    return 1.0f;
}

std::unique_ptr<Scene> SceneLoadTask::TakeScene() {
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (m_State != State::Ready) {
        return nullptr;
    }
    return std::move(m_Scene);
}

void SceneLoadTask::EnableBinding(ResourceManager& resources, const AssetManifest* manifest) {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_BindResources = &resources;
    m_BindManifest = manifest;
    m_BindingEnabled = true;
}

void SceneLoadTask::SetTickBudget(std::size_t entitiesPerTick) noexcept {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_TickBudget = std::max<std::size_t>(1, entitiesPerTick);
}

bool SceneLoadTask::Tick() {
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (!m_WorkerDone) {
        return false; // 解析尚未完成
    }
    if (m_State == State::Failed || m_State == State::Cancelled) {
        return true;
    }
    if (m_State != State::Ready || !m_BindingEnabled || m_Bound) {
        return true; // 无需绑定或已完成
    }
    if (!m_BindInitDone) {
        if (m_Scene) {
            m_Scene->ForEachEntity([this](Entity& entity) { m_BindIds.push_back(entity.id); });
        }
        m_BindInitDone = true;
    }
    std::size_t processed = 0;
    while (m_BindCursor < m_BindIds.size() && processed < m_TickBudget) {
        Entity* entity = (m_Scene != nullptr) ? m_Scene->Find(m_BindIds[m_BindCursor]) : nullptr;
        ++m_BindCursor;
        ++processed;
        if (entity != nullptr && m_BindResources != nullptr) {
            (void)BindEntityResources(*entity, *m_BindResources, m_BindManifest);
        }
    }
    if (m_BindCursor >= m_BindIds.size()) {
        m_Bound = true;
    }
    return m_Bound;
}

} // namespace gs

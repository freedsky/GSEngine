#pragma once

#include <string>
#include <thread>

#include "app/Layer.h"
#include "manager/ui/ImGuiBackend.h"
#include "manager/ui/ManagerState.h"

namespace gs::manager {

// 项目管理器唯一 Layer：编排 ImGui 生命周期、持有界面状态 UiState，并把页签动作落到 core 服务。
class ManagerLayer final : public Layer {
public:
    ManagerLayer();
    ~ManagerLayer() override;

    void OnAttach(EngineContext& ctx) override;
    void OnDetach() override;
    void OnUpdate(float dt) override;
    void OnRender() override;

    [[nodiscard]] const char* GetName() const noexcept override { return "ManagerLayer"; }

private:
    void BindActions();
    void RefreshAll();
    void SyncEditBuffers();
    void AddOrTouchRecent(const std::string& dir, const std::string& name);
    void RemoveRecent(const std::string& dir);
    void UpdateMigrationPreview();

    ImGuiBackend m_ImGui;
    UiState m_Ui;
    ManagerActions m_Actions;
    std::thread m_PublishThread;
    std::thread m_MigrationThread;
    bool m_Ready = false;
};

} // namespace gs::manager

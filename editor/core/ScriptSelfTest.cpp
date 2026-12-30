#include "editor/core/ScriptSelfTest.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "assets/AssetPaths.h"
#include "core/Event.h"
#include "core/Log.h"
#include "editor/core/PlayModeController.h"
#include "editor/core/SceneCommands.h"
#include "editor/core/ScriptHotReload.h"
#include "editor/core/Selection.h"
#include "editor/core/UndoStack.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/Scene.h"
#include "framework/gui/UIImage.h"
#include "framework/physics/Rigidbody2D.h"
#include "framework/SceneSerializer.h"
#include "framework/Transform.h"
#include "platform/FileSystem.h"
#include "platform/Input.h"
#include "scripting/ScriptComponent.h"
#include "scripting/ScriptHostFactory.h"
#include "scripting/ScriptSystem.h"
#include "scripting/gs_script_api.h"

namespace gs::editor {
namespace {

struct TestContext {
    int checks = 0;
    int failures = 0;

    void Check(bool ok, const char* what, int line) {
        ++checks;
        if (!ok) {
            ++failures;
            std::printf("[ScriptSelfTest] FAIL (line %d): %s\n", line, what);
        }
    }
};

#define SCRIPT_CHECK(ctx, ...) (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

std::string ReadEnvString(const char* name) {
    char* buffer = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&buffer, &size, name) != 0 || buffer == nullptr) {
        return {};
    }
    std::string value(buffer);
    std::free(buffer);
    return value;
}

GsEntityId PackEntityId(EntityId id) {
    return (static_cast<GsEntityId>(id.index) << 32) | static_cast<GsEntityId>(id.generation);
}

ScriptComponent* FindScriptComponent(Entity& entity, std::string_view scriptName) {
    for (const auto& component : entity.Components()) {
        auto* scriptComponent = dynamic_cast<ScriptComponent*>(component.get());
        if (scriptComponent != nullptr && scriptComponent->ScriptName() == scriptName) {
            return scriptComponent;
        }
    }
    return nullptr;
}

bool Approx(float a, float b, float epsilon = 1e-4f) {
    return std::fabs(a - b) <= epsilon;
}

struct LogCapture {
    std::vector<std::string> lines;
};

void CaptureSink(void* user, LogLevel level, std::string_view message) {
    (void)level;
    static_cast<LogCapture*>(user)->lines.emplace_back(message);
}

bool HasLog(const LogCapture& capture, std::string_view needle) {
    for (const std::string& line : capture.lines) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

int CountLog(const LogCapture& capture, std::string_view needle) {
    int count = 0;
    for (const std::string& line : capture.lines) {
        if (line.find(needle) != std::string::npos) {
            ++count;
        }
    }
    return count;
}

int FirstLogIndex(const LogCapture& capture, std::string_view needle, int start = 0) {
    for (int i = start; i < static_cast<int>(capture.lines.size()); ++i) {
        if (capture.lines[static_cast<std::size_t>(i)].find(needle) != std::string::npos) {
            return i;
        }
    }
    return -1;
}

// 计数用假宿主：验证 ScriptSystem 接线（实例创建 / 生命周期 / Tick / LateUpdate / Settle）。
class FakeHost final : public IScriptHost {
public:
    bool Initialize() override { return true; }
    void Shutdown() override {}
    std::vector<std::string> ScanTypes() override { return {"PlayerController"}; }
    int GetExecutionOrder(const std::string&) override { return 0; }
    std::vector<ScriptFieldInfo> GetFieldSchema(const std::string&) override { return {}; }
    ScriptInstanceHandle CreateInstance(const std::string&, const std::string&, EntityId, int, int,
                                        int) override {
        ++createCalls;
        return nextHandle++;
    }
    void InvokeLifecycle(ScriptInstanceHandle, ScriptLifecycle phase, float) override {
        ++invocations;
        if (phase == ScriptLifecycle::Awake) {
            ++awakeCalls;
        } else if (phase == ScriptLifecycle::OnEnable) {
            ++enableCalls;
        }
    }
    void Tick(float) override { ++tickCalls; }
    void LateUpdate(float) override { ++lateUpdateCalls; }
    void Settle() override { ++settleCalls; }
    void SetInstanceActive(ScriptInstanceHandle, bool) override { ++setActiveCalls; }
    std::string ExportJson(ScriptInstanceHandle) override { return "{}"; }
    bool SetFields(ScriptInstanceHandle, const std::string&) override { return true; }
    void DestroyInstance(ScriptInstanceHandle handle) override { destroyed.push_back(handle); }
    bool LoadScriptAssembly(const std::string&) override { return true; }
    bool UnloadScriptAssembly() override { return true; }
    usize InstanceCount() const override { return 0; }
    bool IsScriptAssemblyAlive() override { return false; }

    int createCalls = 0;
    int tickCalls = 0;
    int lateUpdateCalls = 0;
    int settleCalls = 0;
    int invocations = 0;
    int awakeCalls = 0;
    int enableCalls = 0;
    int setActiveCalls = 0;
    ScriptInstanceHandle nextHandle = 100;
    std::vector<ScriptInstanceHandle> destroyed;
};

// 输入替身：A 按住+本帧按下，B 本帧抬起，鼠标左键本帧按下。
class StubInput final : public IInput {
public:
    void NewFrame() override {}
    void OnEvent(const Event&) override {}
    bool IsKeyDown(Key key) const override { return key == Key::A; }
    bool WasKeyPressed(Key key) const override { return key == Key::A; }
    bool WasKeyReleased(Key key) const override { return key == Key::B; }
    bool AnyKeyDown() const override { return true; }
    glm::vec2 MousePosition() const override { return {0.0f, 0.0f}; }
    glm::vec2 MouseDelta() const override { return {0.0f, 0.0f}; }
    bool IsMouseButtonDown(MouseButton button) const override { return button == MouseButton::Left; }
    bool WasMouseButtonPressed(MouseButton button) const override {
        return button == MouseButton::Left;
    }
    bool WasMouseButtonReleased(MouseButton) const override { return false; }
    glm::vec2 ScrollDelta() const override { return {0.0f, 0.0f}; }
    std::string_view TextThisFrame() const override { return {}; }
};

void TestEmptyHostUpdateNoSideEffect(TestContext& t) {
    auto& system = ScriptSystem::Instance();
    system.SetHost(nullptr);
    system.ResetSceneState();

    Scene scene("script_s1");
    Entity& entity = scene.CreateEntity("player");
    auto& component = entity.Add<ScriptComponent>("PlayerController");
    component.SetFields(nlohmann::json{{"speed", 4.5}, {"jumpCount", 3}, {"name", "hero"}});

    SCRIPT_CHECK(t, component.TypeName() == "PlayerController");
    SCRIPT_CHECK(t, entity.Has("PlayerController"));
    SCRIPT_CHECK(t, !entity.Has("ScriptComponent")); // TypeName 即脚本类名（D1）
    SCRIPT_CHECK(t, entity.Get<ScriptComponent>() == &component);

    const std::string before = SceneSerializer::SaveToString(scene);
    for (int i = 0; i < 10; ++i) {
        scene.Update(1.0f / 60.0f);
    }
    const std::string after = SceneSerializer::SaveToString(scene);

    SCRIPT_CHECK(t, before == after); // 空宿主下 Update 无副作用
    SCRIPT_CHECK(t, !system.HasHost());
    SCRIPT_CHECK(t, system.ActiveCount() == 0);
    SCRIPT_CHECK(t, system.SceneUpdateCount() == 0);
    SCRIPT_CHECK(t, !system.IsSceneActive());
    SCRIPT_CHECK(t, component.InstanceHandle() == 0);
}

void TestHookWiringWithHost(TestContext& t) {
    auto& system = ScriptSystem::Instance();
    system.SetHost(nullptr);
    system.ResetSceneState();
    FakeHost host;
    system.SetHost(&host);

    Scene scene("script_s1_hook");
    Entity& entity = scene.CreateEntity("actor");
    auto& component = entity.Add<ScriptComponent>("PlayerController");
    component.SetFields(nlohmann::json{{"x", 1}});

    scene.Update(1.0f / 60.0f);
    // 钩子已接线：活跃列表惰性建立 + 创建实例 + Awake/OnEnable + Tick + LateUpdate + Settle。
    SCRIPT_CHECK(t, system.SceneUpdateCount() == 1);
    SCRIPT_CHECK(t, system.ActiveCount() == 1);
    SCRIPT_CHECK(t, system.IsSceneActive());
    SCRIPT_CHECK(t, host.createCalls == 1);
    SCRIPT_CHECK(t, host.awakeCalls == 1);
    SCRIPT_CHECK(t, host.enableCalls == 1);
    SCRIPT_CHECK(t, host.invocations == 2);
    SCRIPT_CHECK(t, host.tickCalls == 1);
    SCRIPT_CHECK(t, host.lateUpdateCalls == 1);
    SCRIPT_CHECK(t, host.settleCalls == 1);
    SCRIPT_CHECK(t, component.InstanceHandle() == 100);

    scene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, host.createCalls == 1); // 已有实例不重复创建
    SCRIPT_CHECK(t, host.invocations == 2); // 生命周期只在创建时发一次
    SCRIPT_CHECK(t, host.tickCalls == 2);
    SCRIPT_CHECK(t, host.lateUpdateCalls == 2);
    SCRIPT_CHECK(t, system.SceneUpdateCount() == 2);

    // 切换场景 → 补发 OnDisable/OnDestroy 并销毁旧实例、重置场景级状态。
    Scene other("script_s1_other");
    other.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, system.SceneUpdateCount() == 1);
    SCRIPT_CHECK(t, system.ActiveCount() == 0);
    SCRIPT_CHECK(t, host.destroyed.size() == 1 && host.destroyed[0] == 100);
    SCRIPT_CHECK(t, host.invocations == 4); // +OnDisable +OnDestroy
    SCRIPT_CHECK(t, host.tickCalls == 3);

    system.SetHost(nullptr);
    system.ResetSceneState();
}

void TestSerializationRoundTrip(TestContext& t) {
    ScriptComponent::RegisterSerializationType("PlayerController");
    ScriptComponent::RegisterSerializationType("PlayerController"); // 幂等

    Scene scene("script_roundtrip");
    Entity& entity = scene.CreateEntity("player");
    auto& component = entity.Add<ScriptComponent>("PlayerController");
    component.SetFields(nlohmann::json{{"speed", 4.5}, {"jumpCount", 3}, {"name", "hero"}});

    const std::string saved = SceneSerializer::SaveToString(scene);
    SCRIPT_CHECK(t, saved == SceneSerializer::SaveToString(scene)); // 两遍 Save 逐字节稳定
    SCRIPT_CHECK(t, saved.find("\"type\": \"PlayerController\"") != std::string::npos);
    SCRIPT_CHECK(t, saved.find("\"script\": \"PlayerController\"") != std::string::npos);
    SCRIPT_CHECK(t, saved.find("\"speed\": 4.5") != std::string::npos);
    SCRIPT_CHECK(t, saved.find("\"jumpCount\": 3") != std::string::npos);

    Scene loaded("loaded");
    std::string error;
    SCRIPT_CHECK(t, SceneSerializer::LoadFromString(loaded, saved, &error));
    SCRIPT_CHECK(t, loaded.EntityCount() == 1);
    Entity* loadedEntity = loaded.FindByName("player");
    SCRIPT_CHECK(t, loadedEntity != nullptr);
    if (loadedEntity != nullptr) {
        auto* loadedComponent = loadedEntity->Get<ScriptComponent>();
        SCRIPT_CHECK(t, loadedComponent != nullptr);
        if (loadedComponent != nullptr) {
            SCRIPT_CHECK(t, loadedComponent->ScriptName() == "PlayerController");
            SCRIPT_CHECK(t, loadedComponent->Enabled());
            SCRIPT_CHECK(t, loadedComponent->Fields()["speed"] == 4.5);
            SCRIPT_CHECK(t, loadedComponent->Fields()["jumpCount"] == 3);
            SCRIPT_CHECK(t, loadedComponent->Fields()["name"] == "hero");
            SCRIPT_CHECK(t, loadedComponent->InstanceHandle() == 0);
        }
    }
    SCRIPT_CHECK(t, SceneSerializer::SaveToString(loaded) == saved); // 往返逐字节稳定

    // enabled=false 往返
    Scene disabledScene("disabled");
    Entity& disabledEntity = disabledScene.CreateEntity("off");
    auto& disabledComponent = disabledEntity.Add<ScriptComponent>("PlayerController");
    disabledComponent.SetEnabled(false);
    const std::string disabledSaved = SceneSerializer::SaveToString(disabledScene);
    SCRIPT_CHECK(t, disabledSaved.find("\"enabled\": false") != std::string::npos);
    Scene disabledLoaded("disabled_loaded");
    SCRIPT_CHECK(t, SceneSerializer::LoadFromString(disabledLoaded, disabledSaved, &error));
    Entity* reloaded = disabledLoaded.FindByName("off");
    SCRIPT_CHECK(t, reloaded != nullptr);
    if (reloaded != nullptr) {
        auto* c = reloaded->Get<ScriptComponent>();
        SCRIPT_CHECK(t, c != nullptr && !c->Enabled());
    }
}

void TestFromJsonValidation(TestContext& t) {
    ScriptComponent component;

    SCRIPT_CHECK(t, !component.FromJson(nlohmann::json::object()));        // 缺 script
    SCRIPT_CHECK(t, !component.FromJson(nlohmann::json{{"script", 123}})); // 非字符串
    SCRIPT_CHECK(t, !component.FromJson(nlohmann::json{{"script", ""}}));  // 空类名（半挂载）
    SCRIPT_CHECK(t, !component.FromJson(nlohmann::json::array()));         // 非对象

    SCRIPT_CHECK(t, component.FromJson(nlohmann::json{{"script", "Foo"}}));
    SCRIPT_CHECK(t, component.ScriptName() == "Foo");
    SCRIPT_CHECK(t, component.Enabled());
    SCRIPT_CHECK(t, component.Fields().is_object() && component.Fields().empty());

    SCRIPT_CHECK(t, component.FromJson(nlohmann::json{
                            {"script", "Foo"}, {"enabled", false}, {"fields", {{"x", 1}}}}));
    SCRIPT_CHECK(t, !component.Enabled());
    SCRIPT_CHECK(t, component.Fields()["x"] == 1);

    // fields 非对象：容错为空对象（不整份拒载）
    SCRIPT_CHECK(t, component.FromJson(nlohmann::json{{"script", "Foo"}, {"fields", 42}}));
    SCRIPT_CHECK(t, component.Fields().is_object() && component.Fields().empty());

    // 半挂载占位：TypeName 用固定名；存档后加载按"跳过并警告"轨道
    Scene placeholderScene("placeholder");
    Entity& placeholderEntity = placeholderScene.CreateEntity("empty_script");
    placeholderEntity.Add(std::make_unique<ScriptComponent>());
    const std::string placeholderSaved = SceneSerializer::SaveToString(placeholderScene);
    SCRIPT_CHECK(t, placeholderSaved.find("\"type\": \"ScriptComponent\"") != std::string::npos);
    SCRIPT_CHECK(t, placeholderSaved.find("\"script\": \"\"") != std::string::npos);
    Scene placeholderLoaded("placeholder_loaded");
    std::string error;
    SCRIPT_CHECK(t, SceneSerializer::LoadFromString(placeholderLoaded, placeholderSaved, &error));
    Entity* loadedPlaceholder = placeholderLoaded.FindByName("empty_script");
    SCRIPT_CHECK(t, loadedPlaceholder != nullptr);
    if (loadedPlaceholder != nullptr) {
        SCRIPT_CHECK(t, loadedPlaceholder->Get<ScriptComponent>() == nullptr);
    }
}

void TestUnknownScriptSkipped(TestContext& t) {
    const std::string text = R"({
  "version": 2,
  "entities": [
    {
      "id": 1,
      "name": "ghost",
      "transform": { "pos": [0, 0, 0], "rot": 0, "scale": [1, 1, 1], "parent": 0 },
      "components": [
        { "type": "NoSuchScript", "script": "NoSuchScript", "enabled": true, "fields": {} }
      ]
    }
  ]
}
)";
    Scene scene("unknown");
    std::string error;
    SCRIPT_CHECK(t, SceneSerializer::LoadFromString(scene, text, &error));
    SCRIPT_CHECK(t, scene.EntityCount() == 1);
    Entity* entity = scene.FindByName("ghost");
    SCRIPT_CHECK(t, entity != nullptr);
    if (entity != nullptr) {
        SCRIPT_CHECK(t, entity->Get<ScriptComponent>() == nullptr); // 未知组件跳过
    }
}

void TestMultipleScriptsAndDedup(TestContext& t) {
    ScriptComponent::RegisterSerializationType("ScriptA");
    ScriptComponent::RegisterSerializationType("ScriptB");

    Scene scene("multi");
    Entity& entity = scene.CreateEntity("multi");
    SCRIPT_CHECK(t, entity.Add(std::make_unique<ScriptComponent>("ScriptA")));
    SCRIPT_CHECK(t, entity.Add(std::make_unique<ScriptComponent>("ScriptB")));
    SCRIPT_CHECK(t, entity.Components().size() == 2);
    SCRIPT_CHECK(t, entity.Has("ScriptA") && entity.Has("ScriptB"));

    // 同类重复挂载按类型名判重替换（组件数不变）
    SCRIPT_CHECK(t, entity.Add(std::make_unique<ScriptComponent>("ScriptA")));
    SCRIPT_CHECK(t, entity.Components().size() == 2);

    const std::string saved = SceneSerializer::SaveToString(scene);
    Scene loaded("multi_loaded");
    std::string error;
    SCRIPT_CHECK(t, SceneSerializer::LoadFromString(loaded, saved, &error));
    SCRIPT_CHECK(t, loaded.EntityCount() == 1);
    Entity* loadedEntity = loaded.FindByName("multi");
    SCRIPT_CHECK(t, loadedEntity != nullptr);
    if (loadedEntity != nullptr) {
        SCRIPT_CHECK(t, loadedEntity->Components().size() == 2);
        SCRIPT_CHECK(t, loadedEntity->Has("ScriptA"));
        SCRIPT_CHECK(t, loadedEntity->Has("ScriptB"));
    }

    // 注册工厂可直接创建空壳（"添加组件"菜单路径）
    std::unique_ptr<Component> created = SceneSerializer::CreateComponent("ScriptA");
    SCRIPT_CHECK(t, created != nullptr);
    SCRIPT_CHECK(t, created != nullptr && dynamic_cast<ScriptComponent*>(created.get()) != nullptr);
}

void TestPendingQueueAndReset(TestContext& t) {
    auto& system = ScriptSystem::Instance();
    system.SetHost(nullptr);
    system.ResetSceneState();

    system.RequestSetEnabled(EntityId{1, 1}, false);
    system.RequestDestroy(EntityId{2, 1});
    SCRIPT_CHECK(t, system.PendingRequestCount() == 2);

    system.ResetSceneState();
    SCRIPT_CHECK(t, system.PendingRequestCount() == 0);
    SCRIPT_CHECK(t, system.ActiveCount() == 0);
    SCRIPT_CHECK(t, !system.IsSceneActive());
    SCRIPT_CHECK(t, system.SceneUpdateCount() == 0);
}

void TestApiTableSkeleton(TestContext& t) {
    const GsScriptApi* api = GsScriptApiGetTable();
    SCRIPT_CHECK(t, api != nullptr);
    SCRIPT_CHECK(t, api == GsScriptApiGetTable()); // 地址稳定
    if (api == nullptr) {
        return;
    }
    SCRIPT_CHECK(t, api->apiVersion == GS_SCRIPT_API_VERSION);
    SCRIPT_CHECK(t, api->apiVersion == 1u);
    SCRIPT_CHECK(t, api->structSize == sizeof(GsScriptApi));
    SCRIPT_CHECK(t, sizeof(GsScriptApi) == 2 * sizeof(uint32_t) + 32 * sizeof(void*));

    // S3：v1 全部 26 个函数落地。
#define SCRIPT_CHECK_FN(field) SCRIPT_CHECK(t, api->field != nullptr)
    SCRIPT_CHECK_FN(log_info);
    SCRIPT_CHECK_FN(log_warn);
    SCRIPT_CHECK_FN(log_error);
    SCRIPT_CHECK_FN(entity_is_valid);
    SCRIPT_CHECK_FN(entity_get_name);
    SCRIPT_CHECK_FN(entity_set_name);
    SCRIPT_CHECK_FN(entity_is_active);
    SCRIPT_CHECK_FN(entity_set_active);
    SCRIPT_CHECK_FN(entity_find_by_name);
    SCRIPT_CHECK_FN(entity_destroy);
    SCRIPT_CHECK_FN(transform_get_local_pos);
    SCRIPT_CHECK_FN(transform_set_local_pos);
    SCRIPT_CHECK_FN(transform_get_local_rot);
    SCRIPT_CHECK_FN(transform_set_local_rot);
    SCRIPT_CHECK_FN(transform_get_local_scale);
    SCRIPT_CHECK_FN(transform_set_local_scale);
    SCRIPT_CHECK_FN(transform_get_world_pos);
    SCRIPT_CHECK_FN(transform_set_world_pos);
    SCRIPT_CHECK_FN(transform_get_parent);
    SCRIPT_CHECK_FN(transform_set_parent);
    SCRIPT_CHECK_FN(time_delta);
    SCRIPT_CHECK_FN(time_since_start);
    SCRIPT_CHECK_FN(input_key_down);
    SCRIPT_CHECK_FN(input_key_pressed);
    SCRIPT_CHECK_FN(input_key_released);
    SCRIPT_CHECK_FN(input_mouse_button_pressed);
    // S5：component 域 6 函数。
    SCRIPT_CHECK_FN(component_get);
    SCRIPT_CHECK_FN(component_is_valid);
    SCRIPT_CHECK_FN(component_get_type);
    SCRIPT_CHECK_FN(component_get_entity);
    SCRIPT_CHECK_FN(component_get_field);
    SCRIPT_CHECK_FN(component_set_field);
#undef SCRIPT_CHECK_FN
}

void TickLogSink(void* user, LogLevel level, std::string_view message) {
    (void)level;
    if (message.find("] tick") != std::string_view::npos) {
        ++(*static_cast<int*>(user));
    }
}

std::string ExeDirectoryUtf8() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length =
            GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return {};
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
    const std::size_t slash = buffer.find_last_of(L"/\\");
    if (slash == std::wstring::npos) {
        return {};
    }
    buffer.resize(slash);
    const int utf8Length = WideCharToMultiByte(CP_UTF8, 0, buffer.data(),
                                               static_cast<int>(buffer.size()), nullptr, 0,
                                               nullptr, nullptr);
    if (utf8Length <= 0) {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(utf8Length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buffer.data(), static_cast<int>(buffer.size()), utf8.data(),
                        utf8Length, nullptr, nullptr);
    return utf8;
}

std::string FindFixtureDll() {
    const std::string env = ReadEnvString("GS_SCRIPT_FIXTURE_DLL");
    if (!env.empty() && FileSystem::Exists(env)) {
        return env;
    }
    const std::string exeDir = ExeDirectoryUtf8();
    const std::vector<std::string> candidates = {
        exeDir + "/ScriptFixture.dll",
        "ScriptFixture.dll",
        "x64/Debug/ScriptFixture.dll",
        "x64/Release/ScriptFixture.dll",
        "tests/fixtures/ScriptFixture/bin/Debug/net10.0/ScriptFixture.dll",
        "tests/fixtures/ScriptFixture/bin/Release/net10.0/ScriptFixture.dll",
    };
    for (const std::string& candidate : candidates) {
        if (!candidate.empty() && candidate[0] != '/' && FileSystem::Exists(candidate)) {
            return candidate;
        }
    }
    return {};
}

void TestS2HostRoundTrip(TestContext& t) {
    const std::string skip = ReadEnvString("GS_SCRIPT_SKIP_HOST_TEST");
    if (!skip.empty()) {
        std::printf("[ScriptSelfTest] 宿主集成档已跳过（GS_SCRIPT_SKIP_HOST_TEST=%s）\n", skip.c_str());
        return;
    }
    const std::string fixture = FindFixtureDll();
    SCRIPT_CHECK(t, !fixture.empty());
    if (fixture.empty()) {
        std::printf("[ScriptSelfTest] 未找到 ScriptFixture.dll（先跑 tools/build_scripts.ps1）\n");
        return;
    }

    std::unique_ptr<IScriptHost> host = CreateDefaultScriptHost();
    SCRIPT_CHECK(t, host != nullptr);
    if (!host) {
        return;
    }
    const bool initOk = host->Initialize();
    SCRIPT_CHECK(t, initOk);
    if (!initOk) {
        return;
    }

    SCRIPT_CHECK(t, host->LoadScriptAssembly(fixture));
    const std::vector<std::string> types = host->ScanTypes();
    bool hasHello = false;
    for (const std::string& name : types) {
        if (name == "HelloScript") {
            hasHello = true;
        }
    }
    SCRIPT_CHECK(t, hasHello);

    int counter = 0;
    Log::AddSink(&TickLogSink, &counter);

    // 1) 建实例 → 300 帧 Tick → 引擎日志计数 = 300（C++ → C# Update → gs_log_info → 引擎日志）
    ScriptInstanceHandle handle = host->CreateInstance("HelloScript", "{}", EntityId{1, 1}, 0, 0, 0);
    SCRIPT_CHECK(t, handle != 0);
    for (int i = 0; i < 300; ++i) {
        host->Tick(1.0f / 60.0f);
    }
    SCRIPT_CHECK(t, counter == 300);
    SCRIPT_CHECK(t, host->ExportJson(handle) == "{}");

    // 2) 销毁后不再更新；重复销毁安全
    host->DestroyInstance(handle);
    host->Tick(1.0f / 60.0f);
    SCRIPT_CHECK(t, counter == 300);
    host->DestroyInstance(handle);
    SCRIPT_CHECK(t, host->InstanceCount() == 0);

    // 3) 卸载 ALC → 重装载 → 再来一遍
    SCRIPT_CHECK(t, host->UnloadScriptAssembly());
    SCRIPT_CHECK(t, host->ScanTypes().empty());
    SCRIPT_CHECK(t, !host->IsScriptAssemblyAlive());
    SCRIPT_CHECK(t, host->LoadScriptAssembly(fixture));
    handle = host->CreateInstance("HelloScript", "{}", EntityId{2, 1}, 0, 0, 0);
    SCRIPT_CHECK(t, handle != 0);
    for (int i = 0; i < 5; ++i) {
        host->Tick(1.0f / 60.0f);
    }
    SCRIPT_CHECK(t, counter == 305);
    host->DestroyInstance(handle);
    SCRIPT_CHECK(t, host->InstanceCount() == 0);

    // 4) 50 轮重载：验证可重复卸装、无句柄泄漏
    int reloadOk = 0;
    for (int round = 0; round < 50; ++round) {
        if (host->LoadScriptAssembly(fixture) && host->UnloadScriptAssembly() &&
            host->InstanceCount() == 0) {
            ++reloadOk;
        }
    }
    SCRIPT_CHECK(t, reloadOk == 50);
    SCRIPT_CHECK(t, !host->IsScriptAssemblyAlive());

    // 5) 场景集成：ScriptSystem 自动创建实例 + 每帧单次 Tick
    SCRIPT_CHECK(t, host->LoadScriptAssembly(fixture));
    Scene scene("script_s2_scene");
    Entity& entity = scene.CreateEntity("runner");
    auto& component = entity.Add<ScriptComponent>("HelloScript");
    ScriptSystem::Instance().SetHost(host.get());
    const int base = counter;
    for (int i = 0; i < 10; ++i) {
        scene.Update(1.0f / 60.0f);
    }
    SCRIPT_CHECK(t, counter == base + 10);
    SCRIPT_CHECK(t, component.InstanceHandle() != 0);
    ScriptSystem::Instance().SetHost(nullptr);
    SCRIPT_CHECK(t, host->InstanceCount() == 0);

    Log::RemoveSink(&TickLogSink, &counter);
    host->Shutdown();
}

// ---- S3 字段反射 / 生命周期 / 执行序 / 安全点 / 异常隔离 / API / 回滚 ----

void TestS3FieldSerialization(IScriptHost& host, TestContext& t, LogCapture& capture) {
    capture.lines.clear();
    ScriptInstanceHandle handle = host.CreateInstance("FieldSample", "{}", EntityId{1, 1}, 0, 0, 0);
    SCRIPT_CHECK(t, handle != 0);
    if (handle == 0) {
        return;
    }
    nlohmann::json defaults = nlohmann::json::parse(host.ExportJson(handle));
    SCRIPT_CHECK(t, defaults["count"] == 1);
    SCRIPT_CHECK(t, defaults["speed"] == 2.5);
    SCRIPT_CHECK(t, defaults["flag"] == true);
    SCRIPT_CHECK(t, defaults["title"] == "hello");
    SCRIPT_CHECK(t, defaults["mode"] == 1);
    SCRIPT_CHECK(t, defaults["nums"] == nlohmann::json::array({1, 2, 3}));
    SCRIPT_CHECK(t, defaults["weights"] == nlohmann::json::array({0.5, 1.5}));
    SCRIPT_CHECK(t, defaults["flags"] == nlohmann::json::array({true, false}));
    SCRIPT_CHECK(t, defaults.contains("nested") && defaults["nested"].is_null());
    SCRIPT_CHECK(t, !defaults.contains("notSerialized"));
    host.DestroyInstance(handle);

    const std::string customJson =
        R"({"count":7,"speed":1.25,"flag":false,"title":"hi \"x\"","mode":2,"nums":[9,8],"weights":[2.5],"flags":[false,true,true],"nested":null,"extra":123})";
    handle = host.CreateInstance("FieldSample", customJson, EntityId{1, 1}, 0, 0, 0);
    SCRIPT_CHECK(t, handle != 0);
    if (handle != 0) {
        nlohmann::json custom = nlohmann::json::parse(host.ExportJson(handle));
        SCRIPT_CHECK(t, custom["count"] == 7);
        SCRIPT_CHECK(t, custom["speed"] == 1.25);
        SCRIPT_CHECK(t, custom["flag"] == false);
        SCRIPT_CHECK(t, custom["title"] == "hi \"x\"");
        SCRIPT_CHECK(t, custom["mode"] == 2);
        SCRIPT_CHECK(t, custom["nums"] == nlohmann::json::array({9, 8}));
        SCRIPT_CHECK(t, custom["weights"] == nlohmann::json::array({2.5}));
        SCRIPT_CHECK(t, custom["flags"] == nlohmann::json::array({false, true, true}));
        SCRIPT_CHECK(t, !custom.contains("extra"));
        host.DestroyInstance(handle);
    }

    // 缺键用默认值 + WARN 汇总一次（类型级只报一次）
    handle = host.CreateInstance("FieldSample", R"({"count":9})", EntityId{1, 1}, 0, 0, 0);
    SCRIPT_CHECK(t, handle != 0);
    if (handle != 0) {
        nlohmann::json partial = nlohmann::json::parse(host.ExportJson(handle));
        SCRIPT_CHECK(t, partial["count"] == 9);
        SCRIPT_CHECK(t, partial["speed"] == 2.5);
        SCRIPT_CHECK(t, partial["title"] == "hello");
        host.DestroyInstance(handle);
    }
    SCRIPT_CHECK(t, CountLog(capture, "字段缺失/类型不符") == 1);
    SCRIPT_CHECK(t, HasLog(capture, "字段无法序列化已跳过"));
    SCRIPT_CHECK(t, HasLog(capture, "nested(Script 引用)"));
}

void TestS3OrderAndLifecycle(IScriptHost& host, TestContext& t, LogCapture& capture) {
    auto& system = ScriptSystem::Instance();
    system.ResetSceneState();
    capture.lines.clear();
    system.SetHost(&host);

    // ---- 执行序：DefaultExecutionOrder(-100/0/100) → 实体创建序 → 组件添加序 ----
    Scene orderScene("s3_order");
    Entity& e1 = orderScene.CreateEntity("E1");
    e1.Add(std::make_unique<ScriptComponent>("OrderLate"));
    {
        auto mid = std::make_unique<ScriptComponent>("OrderMidA");
        mid->SetFields(nlohmann::json{{"label", "m1"}});
        e1.Add(std::move(mid));
    }
    e1.Add(std::make_unique<ScriptComponent>("OrderEarly"));

    Entity& e2 = orderScene.CreateEntity("E2");
    {
        auto mid = std::make_unique<ScriptComponent>("OrderMidB");
        mid->SetFields(nlohmann::json{{"label", "m2"}});
        e2.Add(std::move(mid));
    }

    Entity& e3 = orderScene.CreateEntity("E3");
    {
        auto first = std::make_unique<ScriptComponent>("OrderMidB");
        first->SetFields(nlohmann::json{{"label", "b1"}});
        e3.Add(std::move(first));
        auto second = std::make_unique<ScriptComponent>("OrderMidA");
        second->SetFields(nlohmann::json{{"label", "a1"}});
        e3.Add(std::move(second));
    }

    orderScene.Update(1.0f / 60.0f);
    const int iEarly = FirstLogIndex(capture, "order:early");
    const int iM1 = FirstLogIndex(capture, "order:m1");
    const int iM2 = FirstLogIndex(capture, "order:m2");
    const int iB1 = FirstLogIndex(capture, "order:b1");
    const int iA1 = FirstLogIndex(capture, "order:a1");
    const int iLate = FirstLogIndex(capture, "order:late");
    SCRIPT_CHECK(t, iEarly >= 0 && iM1 > iEarly && iM2 > iM1 && iB1 > iM2 && iA1 > iB1 &&
                        iLate > iA1);
    SCRIPT_CHECK(t, system.ActiveCount() == 6);

    orderScene.Update(1.0f / 60.0f); // 第二帧顺序稳定
    SCRIPT_CHECK(t, CountLog(capture, "order:early") == 2);
    SCRIPT_CHECK(t, CountLog(capture, "order:m1") == 2);
    SCRIPT_CHECK(t, CountLog(capture, "order:late") == 2);

    // ---- 生命周期：Awake→OnEnable→Start→Update→LateUpdate；禁用/启用/销毁安全点 ----
    system.ResetSceneState();
    capture.lines.clear();
    Scene lcScene("s3_lifecycle");
    Entity& probe = lcScene.CreateEntity("Probe");
    probe.Add<ScriptComponent>("LifecycleProbe");
    const EntityId probeId = probe.id;

    lcScene.Update(1.0f / 60.0f);
    const int iAwake = FirstLogIndex(capture, "LifecycleProbe:Awake");
    const int iEnable = FirstLogIndex(capture, "LifecycleProbe:OnEnable");
    const int iStart = FirstLogIndex(capture, "LifecycleProbe:Start");
    const int iUpdate = FirstLogIndex(capture, "LifecycleProbe:Update");
    const int iLateUpdate = FirstLogIndex(capture, "LifecycleProbe:LateUpdate");
    SCRIPT_CHECK(t, iAwake >= 0 && iEnable > iAwake && iStart > iEnable && iUpdate > iStart &&
                        iLateUpdate > iUpdate);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:Awake") == 1);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:Start") == 1);

    lcScene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:Update") == 2);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:LateUpdate") == 2);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:Awake") == 1);

    // 实体停用：安全点补发 OnDisable；停用期间整实体跳过。
    system.RequestSetActive(probeId, false);
    lcScene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:OnDisable") == 1);
    const int updateAfterDisable = CountLog(capture, "LifecycleProbe:Update");
    lcScene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:Update") == updateAfterDisable);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:OnDisable") == 1);

    // 重新启用：安全点补发 OnEnable（不重复 Awake/Start）。
    system.RequestSetActive(probeId, true);
    lcScene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:OnEnable") == 2);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:Awake") == 1);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:Start") == 1);
    lcScene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:Update") == updateAfterDisable + 1);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:Start") == 1);

    // 销毁：安全点补发 OnDisable → OnDestroy，实例销毁，实体本帧兑现。
    system.RequestDestroy(probeId);
    lcScene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:OnDisable") == 2);
    SCRIPT_CHECK(t, CountLog(capture, "LifecycleProbe:OnDestroy") == 1);
    const int iDisable = FirstLogIndex(capture, "LifecycleProbe:OnDisable");
    const int iDestroy = FirstLogIndex(capture, "LifecycleProbe:OnDestroy", iDisable + 1);
    SCRIPT_CHECK(t, iDisable >= 0 && iDestroy > iDisable);
    SCRIPT_CHECK(t, lcScene.FindByName("Probe") == nullptr);
    SCRIPT_CHECK(t, host.InstanceCount() == 0);
    SCRIPT_CHECK(t, system.ActiveCount() == 0);
}

void TestS3FaultIsolation(IScriptHost& host, TestContext& t, LogCapture& capture) {
    auto& system = ScriptSystem::Instance();
    system.ResetSceneState();
    capture.lines.clear();
    system.SetHost(&host);

    Scene scene("s3_fault");
    Entity& bad = scene.CreateEntity("Bad");
    bad.Add<ScriptComponent>("ThrowScript");
    Entity& good = scene.CreateEntity("Good");
    good.Add<ScriptComponent>("GoodScript");

    for (int i = 0; i < 3; ++i) {
        scene.Update(1.0f / 60.0f);
    }
    SCRIPT_CHECK(t, CountLog(capture, "ThrowScript:Update") == 1); // 抛异常后不再被调用
    SCRIPT_CHECK(t, CountLog(capture, "GoodScript:Update") == 3);  // 其他脚本照常
    SCRIPT_CHECK(t, HasLog(capture, "InvalidOperationException"));
    SCRIPT_CHECK(t, HasLog(capture, "boom"));
    SCRIPT_CHECK(t, HasLog(capture, "phase=3"));
    SCRIPT_CHECK(t, host.InstanceCount() == 2); // 实例保留但故障冻结

    // 销毁/停用故障脚本实体也不崩
    system.RequestDestroy(bad.id);
    scene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, scene.FindByName("Bad") == nullptr);
    SCRIPT_CHECK(t, CountLog(capture, "GoodScript:Update") == 4);
    SCRIPT_CHECK(t, host.InstanceCount() == 1);
}

void TestS3SafePointDestroy(IScriptHost& host, TestContext& t, LogCapture& capture) {
    auto& system = ScriptSystem::Instance();
    system.ResetSceneState();
    capture.lines.clear();
    system.SetHost(&host);

    Scene scene("s3_safepoint");
    Entity& victim = scene.CreateEntity("Victim");
    (void)victim;
    Entity& probe = scene.CreateEntity("Probe");
    probe.Add<ScriptComponent>("DestroyProbe");

    scene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, HasLog(capture, "DestroyProbe:victimValid=True"));
    SCRIPT_CHECK(t, HasLog(capture, "DestroyProbe:queued"));
    SCRIPT_CHECK(t, scene.FindByName("Victim") == nullptr); // 本帧末兑现
    SCRIPT_CHECK(t, scene.FindByName("Probe") != nullptr);

    scene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, HasLog(capture, "DestroyProbe:afterValid=False"));
    SCRIPT_CHECK(t, HasLog(capture, "DestroyProbe:afterThrow=yes")); // 失效句柄抛 EntityNotFoundException
}

void TestS3NativeApi(IScriptHost& host, TestContext& t, LogCapture& capture) {
    auto& system = ScriptSystem::Instance();
    system.ResetSceneState();
    capture.lines.clear();
    system.SetHost(&host);

    Scene scene("s3_api");
    Entity& parent = scene.CreateEntity("Parent");
    Entity& child = scene.CreateEntity("Child");
    Entity& target = scene.CreateEntity("Target");
    const GsEntityId parentRaw = PackEntityId(parent.id);
    const GsEntityId childRaw = PackEntityId(child.id);
    const GsEntityId targetRaw = PackEntityId(target.id);

    scene.Update(1.0f / 60.0f); // 绑定当前场景
    const GsScriptApi* api = GsScriptApiGetTable();
    SCRIPT_CHECK(t, api != nullptr);
    if (api == nullptr) {
        return;
    }

    // entity 域
    SCRIPT_CHECK(t, api->entity_is_valid(targetRaw));
    SCRIPT_CHECK(t, !api->entity_is_valid(0));
    SCRIPT_CHECK(t, !api->entity_is_valid(0xFFFFFFFFull));
    const char* name = api->entity_get_name(targetRaw);
    SCRIPT_CHECK(t, name != nullptr && std::string_view{name} == "Target");
    api->entity_set_name(targetRaw, "Target2");
    SCRIPT_CHECK(t, target.name == "Target2");
    GsEntityId foundRaw = 0;
    SCRIPT_CHECK(t, api->entity_find_by_name("Target2", &foundRaw) && foundRaw == targetRaw);
    SCRIPT_CHECK(t, !api->entity_find_by_name("NoSuch", &foundRaw));
    SCRIPT_CHECK(t, api->entity_is_active(targetRaw));
    api->entity_set_active(targetRaw, false);
    SCRIPT_CHECK(t, system.PendingRequestCount() == 1); // 入安全点队列
    scene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, !api->entity_is_active(targetRaw));
    SCRIPT_CHECK(t, !target.active);
    api->entity_set_active(targetRaw, true);
    scene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, api->entity_is_active(targetRaw));

    // transform 域
    const float pos[3] = {1.0f, 2.0f, 3.0f};
    api->transform_set_local_pos(targetRaw, pos);
    float out3[3] = {};
    api->transform_get_local_pos(targetRaw, out3);
    SCRIPT_CHECK(t, Approx(out3[0], 1.0f) && Approx(out3[1], 2.0f) && Approx(out3[2], 3.0f));

    const float angle = 0.78539816339f; // 45°
    const float rot[4] = {0.0f, 0.0f, std::sin(angle), std::cos(angle)};
    api->transform_set_local_rot(targetRaw, rot);
    float out4[4] = {};
    api->transform_get_local_rot(targetRaw, out4);
    SCRIPT_CHECK(t, Approx(out4[0], 0.0f) && Approx(out4[1], 0.0f) &&
                        Approx(out4[2], rot[2]) && Approx(out4[3], rot[3]));

    const float scale[3] = {2.0f, 3.0f, 4.0f};
    api->transform_set_local_scale(targetRaw, scale);
    api->transform_get_local_scale(targetRaw, out3);
    SCRIPT_CHECK(t, Approx(out3[0], 2.0f) && Approx(out3[1], 3.0f) && Approx(out3[2], 4.0f));

    // 父子层级 + 世界坐标
    const float parentPos[3] = {10.0f, 0.0f, 0.0f};
    api->transform_set_local_pos(parentRaw, parentPos);
    api->transform_set_local_pos(childRaw, pos);
    api->transform_set_parent(childRaw, parentRaw);
    GsEntityId outParent = 0;
    SCRIPT_CHECK(t, api->transform_get_parent(childRaw, &outParent) && outParent == parentRaw);
    api->transform_get_world_pos(childRaw, out3);
    SCRIPT_CHECK(t, Approx(out3[0], 11.0f) && Approx(out3[1], 2.0f) && Approx(out3[2], 3.0f));
    const float world[3] = {20.0f, 5.0f, 0.0f};
    api->transform_set_world_pos(childRaw, world);
    api->transform_get_local_pos(childRaw, out3);
    SCRIPT_CHECK(t, Approx(out3[0], 10.0f) && Approx(out3[1], 5.0f) && Approx(out3[2], 0.0f));
    api->transform_set_parent(childRaw, 0);
    SCRIPT_CHECK(t, !api->transform_get_parent(childRaw, &outParent));
    api->transform_get_world_pos(childRaw, out3);
    SCRIPT_CHECK(t, Approx(out3[0], 10.0f) && Approx(out3[1], 5.0f) && Approx(out3[2], 0.0f));

    // time 域
    scene.Update(0.5f);
    SCRIPT_CHECK(t, Approx(api->time_delta(), 0.5f));
    const double firstElapsed = api->time_since_start();
    SCRIPT_CHECK(t, firstElapsed > 0.0);
    scene.Update(0.25f);
    SCRIPT_CHECK(t, Approx(api->time_delta(), 0.25f));
    SCRIPT_CHECK(t, api->time_since_start() > firstElapsed);

    // input 域
    StubInput stub;
    system.SetInput(&stub);
    SCRIPT_CHECK(t, api->input_key_down(static_cast<int32_t>(gs::Key::A)));
    SCRIPT_CHECK(t, api->input_key_pressed(static_cast<int32_t>(gs::Key::A)));
    SCRIPT_CHECK(t, !api->input_key_released(static_cast<int32_t>(gs::Key::A)));
    SCRIPT_CHECK(t, api->input_key_released(static_cast<int32_t>(gs::Key::B)));
    SCRIPT_CHECK(t, api->input_mouse_button_pressed(0));
    SCRIPT_CHECK(t, !api->input_mouse_button_pressed(2));
    SCRIPT_CHECK(t, !api->input_key_down(-1));
    SCRIPT_CHECK(t, !api->input_key_down(9999));
    SCRIPT_CHECK(t, !api->input_mouse_button_pressed(99));
    system.SetInput(nullptr);
    SCRIPT_CHECK(t, !api->input_key_down(static_cast<int32_t>(gs::Key::A)));

    // 失效实体 API：安全默认值，不崩
    const GsEntityId bogus = (999ull << 32) | 1ull;
    float zeros[3] = {1.0f, 1.0f, 1.0f};
    api->transform_get_local_pos(bogus, zeros);
    SCRIPT_CHECK(t, zeros[0] == 0.0f && zeros[1] == 0.0f && zeros[2] == 0.0f);
    SCRIPT_CHECK(t, api->entity_get_name(bogus) == nullptr);
    SCRIPT_CHECK(t, !api->transform_get_parent(bogus, &outParent));
    api->entity_destroy(bogus); // 无效 id 不入队
    SCRIPT_CHECK(t, system.PendingRequestCount() == 0);

    system.ResetSceneState();
}

void TestS3ManagedApiProbe(IScriptHost& host, TestContext& t, LogCapture& capture) {
    auto& system = ScriptSystem::Instance();
    system.ResetSceneState();
    capture.lines.clear();
    system.SetHost(&host);

    Scene scene("s3_probe");
    Entity& target = scene.CreateEntity("Target");
    (void)target;
    Entity& probe = scene.CreateEntity("Probe");
    auto script = std::make_unique<ScriptComponent>("ApiProbe");
    script->SetFields(nlohmann::json{{"targetName", "Target"}});
    probe.Add(std::move(script));

    StubInput stub;
    system.SetInput(&stub);
    scene.Update(1.0f / 60.0f);

    SCRIPT_CHECK(t, HasLog(capture, "ApiProbe:found=True"));
    SCRIPT_CHECK(t, HasLog(capture, "ApiProbe:name=Target"));
    SCRIPT_CHECK(t, HasLog(capture, "ApiProbe:world=1,2,3"));
    SCRIPT_CHECK(t, HasLog(capture, "ApiProbe:findRenamed=True"));
    SCRIPT_CHECK(t, HasLog(capture, "ApiProbe:delta=True:elapsed=True"));
    SCRIPT_CHECK(t, HasLog(capture, "ApiProbe:key=True:True:False"));
    SCRIPT_CHECK(t, HasLog(capture, "ApiProbe:mouse=True"));
    SCRIPT_CHECK(t, HasLog(capture, "ApiProbe:missingValid=False"));
    SCRIPT_CHECK(t, HasLog(capture, "ApiProbe:throw=yes"));

    Entity* renamed = scene.FindByName("RenamedTarget");
    SCRIPT_CHECK(t, renamed != nullptr);
    if (renamed != nullptr) {
        SCRIPT_CHECK(t, Approx(renamed->transform.GetLocalPosition().x, 1.0f));
    }
    system.SetInput(nullptr);
    system.ResetSceneState();
}

void TestS3PlayRollback(IScriptHost& host, TestContext& t, LogCapture& capture) {
    auto& system = ScriptSystem::Instance();
    system.ResetSceneState();
    capture.lines.clear();
    system.SetHost(&host);

    Scene scene("s3_rollback");
    Entity& entity = scene.CreateEntity("Counter");
    auto script = std::make_unique<ScriptComponent>("CounterScript");
    script->SetFields(nlohmann::json{{"ticks", 5}});
    entity.Add(std::move(script));

    Selection selection;
    UndoStack undo;
    PlayModeController play;

    SCRIPT_CHECK(t, play.Play(scene, selection, undo));
    SCRIPT_CHECK(t, play.IsPlaying());
    for (int i = 0; i < 10; ++i) {
        scene.Update(1.0f / 60.0f);
    }
    system.FlushSnapshots(scene);
    Entity* counterEntity = scene.FindByName("Counter");
    SCRIPT_CHECK(t, counterEntity != nullptr);
    if (counterEntity != nullptr) {
        ScriptComponent* component = FindScriptComponent(*counterEntity, "CounterScript");
        SCRIPT_CHECK(t, component != nullptr && component->Fields()["ticks"] == 15);
    }
    SCRIPT_CHECK(t, SceneSerializer::SaveToString(scene).find("\"ticks\": 15") !=
                        std::string::npos);

    // 停播：实例销毁 + 快照回滚 → 字段恢复为 5。
    SCRIPT_CHECK(t, play.Stop(scene, nullptr, selection, undo));
    SCRIPT_CHECK(t, !play.IsRunning());
    SCRIPT_CHECK(t, host.InstanceCount() == 0);
    counterEntity = scene.FindByName("Counter");
    SCRIPT_CHECK(t, counterEntity != nullptr);
    if (counterEntity != nullptr) {
        ScriptComponent* component = FindScriptComponent(*counterEntity, "CounterScript");
        SCRIPT_CHECK(t, component != nullptr && component->Fields()["ticks"] == 5);
        SCRIPT_CHECK(t, component != nullptr && component->InstanceHandle() == 0);
    }

    // 再次 Play：从回滚后的 5 起算，3 帧 → 8。
    SCRIPT_CHECK(t, play.Play(scene, selection, undo));
    for (int i = 0; i < 3; ++i) {
        scene.Update(1.0f / 60.0f);
    }
    system.FlushSnapshots(scene);
    counterEntity = scene.FindByName("Counter");
    SCRIPT_CHECK(t, counterEntity != nullptr);
    if (counterEntity != nullptr) {
        ScriptComponent* component = FindScriptComponent(*counterEntity, "CounterScript");
        SCRIPT_CHECK(t, component != nullptr && component->Fields()["ticks"] == 8);
    }
    SCRIPT_CHECK(t, play.Stop(scene, nullptr, selection, undo));
    counterEntity = scene.FindByName("Counter");
    SCRIPT_CHECK(t, counterEntity != nullptr);
    if (counterEntity != nullptr) {
        ScriptComponent* component = FindScriptComponent(*counterEntity, "CounterScript");
        SCRIPT_CHECK(t, component != nullptr && component->Fields()["ticks"] == 5);
    }
    SCRIPT_CHECK(t, host.InstanceCount() == 0);
    system.ResetSceneState();
}

void TestS3UndoRedoScriptFields(TestContext& t) {
    Scene scene("s3_undo");
    Entity& entity = scene.CreateEntity("Player");
    auto& component = entity.Add<ScriptComponent>("FieldSample");
    component.SetFields(nlohmann::json{{"count", 1}, {"speed", 2.5}});

    nlohmann::json before = nlohmann::json::object();
    component.ToJson(before);
    component.SetFields(nlohmann::json{{"count", 7}, {"speed", 9.5}});
    nlohmann::json after = nlohmann::json::object();
    component.ToJson(after);

    UndoStack stack;
    stack.Push(std::make_unique<ComponentFieldCommand>(scene, nullptr, entity.id, "FieldSample",
                                                       before, after, "修改 FieldSample"));
    SCRIPT_CHECK(t, stack.CanUndo());
    SCRIPT_CHECK(t, stack.Undo());
    SCRIPT_CHECK(t, component.Fields()["count"] == 1);
    SCRIPT_CHECK(t, component.Fields()["speed"] == 2.5);
    SCRIPT_CHECK(t, stack.Redo());
    SCRIPT_CHECK(t, component.Fields()["count"] == 7);
    SCRIPT_CHECK(t, component.Fields()["speed"] == 9.5);

    const std::string saved = SceneSerializer::SaveToString(scene);
    SCRIPT_CHECK(t, saved == SceneSerializer::SaveToString(scene));
    SCRIPT_CHECK(t, saved.find("\"count\": 7") != std::string::npos);
    SCRIPT_CHECK(t, saved.find("\"type\": \"FieldSample\"") != std::string::npos);
}

// ---- S4：动态注册 / 字段元数据 / 热重载 ----

void TestS4DynamicRegistration(TestContext& t) {
    LogCapture capture;
    Log::AddSink(&CaptureSink, &capture);

    // 类名撞内置组件 TypeName → 拒绝加载 + ERROR，不覆盖内置工厂。
    SCRIPT_CHECK(t, !gs::ScriptComponent::RegisterSerializationType("SpriteRenderer"));
    SCRIPT_CHECK(t, gs::ScriptComponent::IsScriptRejected("SpriteRenderer"));
    SCRIPT_CHECK(t, HasLog(capture, "与内置/已注册组件类型冲突"));
    std::unique_ptr<gs::Component> builtin = gs::SceneSerializer::CreateComponent("SpriteRenderer");
    SCRIPT_CHECK(t, builtin != nullptr &&
                        dynamic_cast<gs::ScriptComponent*>(builtin.get()) == nullptr);

    // 正常脚本类动态注册：CreateComponent 得到带类名的 ScriptComponent（Add Component 可用）。
    SCRIPT_CHECK(t, gs::ScriptComponent::RegisterSerializationType("S4DynamicScript"));
    SCRIPT_CHECK(t, !gs::ScriptComponent::IsScriptRejected("S4DynamicScript"));
    std::unique_ptr<gs::Component> created =
        gs::SceneSerializer::CreateComponent("S4DynamicScript");
    auto* asScript = dynamic_cast<gs::ScriptComponent*>(created.get());
    SCRIPT_CHECK(t, asScript != nullptr && asScript->ScriptName() == "S4DynamicScript");
    const std::vector<std::string> names = gs::ScriptComponent::RegisteredScriptNames();
    SCRIPT_CHECK(t, std::find(names.begin(), names.end(), "S4DynamicScript") != names.end());
    SCRIPT_CHECK(t, gs::ScriptComponent::RegisterSerializationType("S4DynamicScript")); // 幂等

    Log::RemoveSink(&CaptureSink, &capture);
}

void TestS4HotReloadLogic(TestContext& t) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "gs_s4_hotreload_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "scripts", ec);
    const fs::path scriptFile = root / "scripts" / "Probe.cs";
    {
        std::ofstream out(scriptFile);
        out << "// v1\n";
    }
    const fs::path builtDll = root / "built_Scripts.dll";
    {
        std::ofstream out(builtDll, std::ios::binary);
        out << "dummy";
    }
    const fs::path staged = root / "staged" / "ScriptsHot.dll";

    gs::editor::ScriptHotReload hot;
    int buildCalls = 0;
    bool buildOk = true;
    hot.SetBuildRunner([&](const std::string&, const std::string&, const std::string&,
                           std::string* log) {
        ++buildCalls;
        if (log != nullptr) {
            *log = buildOk ? "Build succeeded." : "error CS1002: ; expected";
        }
        return buildOk;
    });
    hot.Configure((root / "scripts").string(),
                  (root / "scripts" / "Scripts.csproj").string(), "Debug", builtDll.string(),
                  staged.string());
    SCRIPT_CHECK(t, hot.IsConfigured());
    SCRIPT_CHECK(t, hot.GetTiming() == gs::editor::ScriptHotReload::Timing::OnStop);
    SCRIPT_CHECK(t, !hot.Update(0.25f, true, nullptr)); // 基线扫描无改动

    // 文件改动 → 轮询发现 → debounce 0.5s 内不构建 → 静默满 0.5s 构建。
    {
        std::ofstream out(scriptFile);
        out << "// v2\n";
    }
    fs::last_write_time(scriptFile, fs::last_write_time(scriptFile) + std::chrono::seconds(2), ec);
    (void)hot.Update(0.25f, true, nullptr);
    SCRIPT_CHECK(t, hot.Status().find("等待保存稳定") != std::string::npos);
    SCRIPT_CHECK(t, !hot.Update(0.30f, true, nullptr));
    SCRIPT_CHECK(t, buildCalls == 0);
    const bool triggered = hot.Update(0.25f, true, nullptr);
    SCRIPT_CHECK(t, triggered && buildCalls == 1 && hot.BuildCount() == 1);
    SCRIPT_CHECK(t, hot.LastBuildSucceeded() && hot.SuccessCount() == 1);
    // 默认停播后重载：播放中只编译，不请求重载。
    SCRIPT_CHECK(t, hot.WaitingForStop());
    SCRIPT_CHECK(t, !gs::ScriptSystem::Instance().HasPendingReload());

    // 停播后：等待解除并请求重载（宿主为空时 Apply 清掉挂起）。
    gs::Scene dummy("s4_hot_dummy");
    (void)hot.Update(0.016f, false, &dummy);
    SCRIPT_CHECK(t, !hot.WaitingForStop());
    SCRIPT_CHECK(t, hot.Status() == "已重载");
    SCRIPT_CHECK(t, !gs::ScriptSystem::Instance().HasPendingReload());

    // 立即重载模式：播放中构建成功 → 安全点挂起重载请求。
    hot.SetTiming(gs::editor::ScriptHotReload::Timing::Immediate);
    SCRIPT_CHECK(t, hot.BuildNow(true, nullptr));
    SCRIPT_CHECK(t, gs::ScriptSystem::Instance().HasPendingReload());
    SCRIPT_CHECK(t, hot.Status().find("立即热重载") != std::string::npos);
    gs::ScriptSystem::Instance().ApplyPendingReload(dummy);
    SCRIPT_CHECK(t, !gs::ScriptSystem::Instance().HasPendingReload());

    // 构建失败：保留上次成功版本，不请求重载，输出错误日志。
    buildOk = false;
    SCRIPT_CHECK(t, hot.BuildNow(false, &dummy));
    SCRIPT_CHECK(t, hot.LastBuildFailed() && hot.FailureCount() == 1 && hot.SuccessCount() == 2);
    SCRIPT_CHECK(t, !gs::ScriptSystem::Instance().HasPendingReload());
    SCRIPT_CHECK(t, hot.LastBuildLog().find("CS1002") != std::string::npos);

    fs::remove_all(root, ec);
}

// 真实 dotnet build 链路（默认 BuildRunner）：临时脚本工程引用 SDK ref 程序集 → 编译产出 → 复制装载副本。
void TestS4RealBuildChain(TestContext& t) {
    const std::string skip = ReadEnvString("GS_SCRIPT_SKIP_HOST_TEST");
    if (!skip.empty()) {
        return;
    }
    namespace fs = std::filesystem;
    const std::string exeDir = ExeDirectoryUtf8();
    const std::string refDll = exeDir + "/ref/GsScripting.dll";
    SCRIPT_CHECK(t, FileSystem::Exists(refDll));
    if (!FileSystem::Exists(refDll)) {
        return;
    }
    const fs::path root = fs::temp_directory_path() / "gs_s4_realbuild_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "scripts", ec);
    const fs::path csproj = root / "scripts" / "Scripts.csproj";
    {
        std::ofstream out(csproj);
        out << "<Project Sdk=\"Microsoft.NET.Sdk\">\n"
               "  <PropertyGroup>\n"
               "    <TargetFramework>net10.0</TargetFramework>\n"
               "    <AssemblyName>Scripts</AssemblyName>\n"
               "    <ImplicitUsings>disable</ImplicitUsings>\n"
               "    <Nullable>enable</Nullable>\n"
               "    <OutputPath>..\\build\\Debug\\</OutputPath>\n"
               "    <AppendTargetFrameworkToOutputPath>false</AppendTargetFrameworkToOutputPath>\n"
               "  </PropertyGroup>\n"
               "  <ItemGroup>\n"
               "    <Reference Include=\"GsScripting\">\n"
            << "      <HintPath>" << refDll << "</HintPath>\n"
               "      <Private>false</Private>\n"
               "    </Reference>\n"
               "  </ItemGroup>\n"
               "</Project>\n";
    }
    {
        std::ofstream out(root / "scripts" / "HotProbe.cs");
        out << "using GsScripting;\n"
               "namespace TempScripts;\n"
               "public sealed class HotProbe : Script {\n"
               "    [SerializeField] private int value = 1;\n"
               "    public override void Update(float dt) { }\n"
               "}\n";
    }
    gs::editor::ScriptHotReload hot;
    hot.Configure((root / "scripts").generic_string(), csproj.generic_string(), "Debug",
                  (root / "build" / "Debug" / "Scripts.dll").generic_string(),
                  (root / "staged" / "ScriptsHot.dll").generic_string());
    Scene dummy("s4_realbuild");
    SCRIPT_CHECK(t, hot.BuildNow(false, &dummy)); // 走默认 dotnet build 真实链路（宿主为空，不装载）
    SCRIPT_CHECK(t, hot.SuccessCount() == 1 && hot.LastBuildSucceeded());
    if (!hot.LastBuildSucceeded()) {
        std::printf("[ScriptSelfTest] 真实构建失败日志:\n%s\n", hot.LastBuildLog().c_str());
    }
    SCRIPT_CHECK(t, FileSystem::Exists((root / "build" / "Debug" / "Scripts.dll").string()));
    SCRIPT_CHECK(t, FileSystem::Exists((root / "staged" / "ScriptsHot_1.dll").string()));
    fs::remove_all(root, ec);
}

void TestS4SchemaAndReload(IScriptHost& host, const std::string& fixture, TestContext& t,
                           LogCapture& capture) {
    auto& system = ScriptSystem::Instance();

    // S4.4 字段元数据（Inspector 卡片数据源）：类型映射 + 枚举名/值。
    const std::vector<ScriptFieldInfo> schema = host.GetFieldSchema("FieldSample");
    SCRIPT_CHECK(t, schema.size() == 9);
    auto findField = [&](const std::string& name) -> const ScriptFieldInfo* {
        for (const ScriptFieldInfo& info : schema) {
            if (info.name == name) {
                return &info;
            }
        }
        return nullptr;
    };
    const ScriptFieldInfo* countField = findField("count");
    const ScriptFieldInfo* speedField = findField("speed");
    const ScriptFieldInfo* flagField = findField("flag");
    const ScriptFieldInfo* titleField = findField("title");
    const ScriptFieldInfo* modeField = findField("mode");
    const ScriptFieldInfo* numsField = findField("nums");
    const ScriptFieldInfo* weightsField = findField("weights");
    const ScriptFieldInfo* flagsField = findField("flags");
    const ScriptFieldInfo* nestedField = findField("nested");
    SCRIPT_CHECK(t, countField != nullptr && countField->type == "int");
    SCRIPT_CHECK(t, speedField != nullptr && speedField->type == "float");
    SCRIPT_CHECK(t, flagField != nullptr && flagField->type == "bool");
    SCRIPT_CHECK(t, titleField != nullptr && titleField->type == "string");
    SCRIPT_CHECK(t, modeField != nullptr && modeField->type == "enum");
    if (modeField != nullptr) {
        SCRIPT_CHECK(t, modeField->enumNames ==
                            std::vector<std::string>{"Low", "Mid", "High"});
        SCRIPT_CHECK(t, modeField->enumValues == std::vector<int>{0, 1, 2});
    }
    SCRIPT_CHECK(t, numsField != nullptr && numsField->type == "int[]");
    SCRIPT_CHECK(t, weightsField != nullptr && weightsField->type == "float[]");
    SCRIPT_CHECK(t, flagsField != nullptr && flagsField->type == "bool[]");
    SCRIPT_CHECK(t, nestedField != nullptr && nestedField->type == "script");
    SCRIPT_CHECK(t, host.GetFieldSchema("HelloScript").empty());
    SCRIPT_CHECK(t, host.GetFieldSchema("NoSuchScript").empty());

    // S4.5 热重载：导出字段 → 卸旧 ALC → 装新 → 按字段块重建实例（Play 不中断）。
    system.ResetSceneState();
    capture.lines.clear();
    system.SetHost(&host);
    Scene scene("s4_reload");
    Entity& counter = scene.CreateEntity("Counter");
    auto script = std::make_unique<ScriptComponent>("CounterScript");
    script->SetFields(nlohmann::json{{"ticks", 5}});
    counter.Add(std::move(script));
    for (int i = 0; i < 3; ++i) {
        scene.Update(1.0f / 60.0f);
    }
    system.FlushSnapshots(scene);
    ScriptComponent* counterComp = FindScriptComponent(counter, "CounterScript");
    SCRIPT_CHECK(t, counterComp != nullptr && counterComp->Fields()["ticks"] == 8);
    const u64 beforeReload = system.ReloadCount();
    system.RequestReload(fixture);
    scene.Update(1.0f / 60.0f); // 安全点结算重载
    SCRIPT_CHECK(t, system.ReloadCount() == beforeReload + 1);
    SCRIPT_CHECK(t, system.LastReloadMs() >= 0.0);
    SCRIPT_CHECK(t, counterComp != nullptr && counterComp->InstanceHandle() != 0);
    SCRIPT_CHECK(t, counterComp != nullptr && !counterComp->ClassMissing());
    // 重载发生在安全点（Tick 之后）：导出的是本帧 Update 后的最新值 9。
    SCRIPT_CHECK(t, counterComp != nullptr && counterComp->Fields()["ticks"] == 9);
    SCRIPT_CHECK(t, HasLog(capture, "脚本热重载: 完成"));
    scene.Update(1.0f / 60.0f); // 重载后新实例继续 Update（Start 重新懒调）
    system.FlushSnapshots(scene);
    SCRIPT_CHECK(t, counterComp != nullptr && counterComp->Fields()["ticks"] == 10);

    // 类已删/改名：组件实例置空、JSON 块保留、ClassMissing 置位（Inspector 红条）。
    Entity& gone = scene.CreateEntity("Gone");
    auto deleted = std::make_unique<ScriptComponent>("DeletedScript");
    deleted->SetFields(nlohmann::json{{"hp", 42}, {"title", "hero"}});
    gone.Add(std::move(deleted));
    scene.Update(1.0f / 60.0f);
    ScriptComponent* goneComp = FindScriptComponent(gone, "DeletedScript");
    SCRIPT_CHECK(t, goneComp != nullptr);
    if (goneComp != nullptr) {
        SCRIPT_CHECK(t, goneComp->ClassMissing());
        SCRIPT_CHECK(t, goneComp->InstanceHandle() == 0);
        SCRIPT_CHECK(t, goneComp->Fields()["hp"] == 42);
        SCRIPT_CHECK(t, goneComp->Fields()["title"] == "hero");
    }
    const std::string saved = SceneSerializer::SaveToString(scene);
    SCRIPT_CHECK(t, saved.find("\"script\": \"DeletedScript\"") != std::string::npos);
    SCRIPT_CHECK(t, saved.find("\"hp\": 42") != std::string::npos);
    SCRIPT_CHECK(t, saved.find("\"title\": \"hero\"") != std::string::npos);
    // 再次重载（类仍不存在）：字段块仍在、ClassMissing 仍置位。
    system.RequestReload(fixture);
    scene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, goneComp != nullptr && goneComp->ClassMissing() &&
                        goneComp->Fields()["hp"] == 42);
    SCRIPT_CHECK(t, SceneSerializer::SaveToString(scene).find("\"hp\": 42") !=
                        std::string::npos);
    system.ResetSceneState();
}

// Play 中 Inspector 修改脚本字段：实时回填运行实例（SetFields），热重载后仍保留。
void TestS4RuntimeFields(IScriptHost& host, const std::string& fixture, TestContext& t) {
    auto& system = ScriptSystem::Instance();
    system.ResetSceneState();
    system.SetHost(&host);
    Scene scene("s4_runtime_fields");
    Entity& entity = scene.CreateEntity("Counter");
    auto script = std::make_unique<ScriptComponent>("CounterScript");
    script->SetFields(nlohmann::json{{"ticks", 5}});
    entity.Add(std::move(script));
    scene.Update(1.0f / 60.0f);
    ScriptComponent* comp = FindScriptComponent(entity, "CounterScript");
    SCRIPT_CHECK(t, comp != nullptr && comp->InstanceHandle() != 0);
    if (comp == nullptr) {
        return;
    }
    const ScriptInstanceHandle handle = comp->InstanceHandle();
    SCRIPT_CHECK(t, host.SetFields(handle, R"({"ticks":100})"));
    scene.Update(1.0f / 60.0f); // Update: 100 → 101
    system.FlushSnapshots(scene);
    SCRIPT_CHECK(t, comp->Fields()["ticks"] == 101);
    SCRIPT_CHECK(t, !host.SetFields(handle, "not-json"));
    SCRIPT_CHECK(t, !host.SetFields(0, R"({"ticks":1})"));
    SCRIPT_CHECK(t, !host.SetFields(handle, "[1,2,3]"));

    // 运行时改写 → 立即 Flush → 热重载导出并回填保留。
    SCRIPT_CHECK(t, host.SetFields(handle, R"({"ticks":500})"));
    system.FlushSnapshots(scene);
    SCRIPT_CHECK(t, comp->Fields()["ticks"] == 500);
    system.RequestReload(fixture);
    scene.Update(1.0f / 60.0f); // Tick 500→501 → 安全点导出 501 → 重载重建
    SCRIPT_CHECK(t, comp->Fields()["ticks"] == 501);
    scene.Update(1.0f / 60.0f); // 新实例继续 501→502
    system.FlushSnapshots(scene);
    SCRIPT_CHECK(t, comp->Fields()["ticks"] == 502);
    system.ResetSceneState();

    // 编辑态（未绑定场景）热重载：只换程序集与类型，不创建实例、不跑 Awake/OnEnable；
    // 进入播放（scene.Update 绑定）后才创建并继续累计字段。
    Scene editScene("s4_edit_reload");
    Entity& editEntity = editScene.CreateEntity("EditCounter");
    auto editScript = std::make_unique<ScriptComponent>("CounterScript");
    editScript->SetFields(nlohmann::json{{"ticks", 3}});
    editEntity.Add(std::move(editScript));
    ScriptComponent* editComp = FindScriptComponent(editEntity, "CounterScript");
    system.RequestReload(fixture);
    system.ApplyPendingReload(editScene);
    SCRIPT_CHECK(t, editComp != nullptr && editComp->InstanceHandle() == 0);
    SCRIPT_CHECK(t, editComp != nullptr && editComp->Fields()["ticks"] == 3);
    editScene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, editComp != nullptr && editComp->InstanceHandle() != 0);
    system.FlushSnapshots(editScene);
    SCRIPT_CHECK(t, editComp != nullptr && editComp->Fields()["ticks"] == 4);
    system.ResetSceneState();
}

// S5 组件访问协议：native 6 函数（句柄有效性 / 通用字段读写 / 失效句柄）。
void TestS5ComponentAccess(IScriptHost& host, TestContext& t) {
    auto& system = ScriptSystem::Instance();
    system.ResetSceneState();
    system.SetHost(&host);

    Scene scene("s5_components");
    Entity& box = scene.CreateEntity("Box");
    auto& sprite = box.Add<SpriteRenderer>();
    sprite.color = {1.0f, 0.5f, 0.25f, 1.0f};
    sprite.size = {32.0f, 16.0f};
    sprite.layer = 2;
    auto& rigid = box.Add<Rigidbody2D>();
    rigid.gravityScale = 1.0f;
    auto& image = box.Add<gs::gui::UIImage>();
    image.color = {1.0f, 1.0f, 1.0f, 1.0f};
    scene.Update(1.0f / 60.0f); // 绑定当前场景

    const GsScriptApi* api = GsScriptApiGetTable();
    const GsEntityId boxRaw = PackEntityId(box.id);
    GsComponentId spriteHandle = 0;
    SCRIPT_CHECK(t, api->component_get(boxRaw, "SpriteRenderer", &spriteHandle) &&
                        spriteHandle != 0);
    SCRIPT_CHECK(t, api->component_is_valid(spriteHandle));
    const char* type = api->component_get_type(spriteHandle);
    SCRIPT_CHECK(t, type != nullptr && std::string_view{type} == "SpriteRenderer");
    SCRIPT_CHECK(t, api->component_get_entity(spriteHandle) == boxRaw);
    const char* layerText = api->component_get_field(spriteHandle, "layer");
    SCRIPT_CHECK(t, layerText != nullptr && std::string_view{layerText} == "2");
    SCRIPT_CHECK(t, api->component_set_field(spriteHandle, "layer", "7") && sprite.layer == 7);
    SCRIPT_CHECK(t, api->component_set_field(spriteHandle, "color", "[0.25,0.5,0.75,1.0]"));
    SCRIPT_CHECK(t, Approx(sprite.color.r, 0.25f) && Approx(sprite.color.g, 0.5f) &&
                        Approx(sprite.color.b, 0.75f));
    SCRIPT_CHECK(t, api->component_set_field(spriteHandle, "size", "[64,32]"));
    SCRIPT_CHECK(t, Approx(sprite.size.x, 64.0f) && Approx(sprite.size.y, 32.0f));
    SCRIPT_CHECK(t, !api->component_set_field(spriteHandle, "noSuchField", "1"));
    SCRIPT_CHECK(t, !api->component_set_field(spriteHandle, "layer", "not-json"));
    SCRIPT_CHECK(t, !api->component_set_field(spriteHandle, "type", "\"X\""));
    const char* typeField = api->component_get_field(spriteHandle, "type");
    SCRIPT_CHECK(t, typeField != nullptr && std::string_view{typeField} == "\"SpriteRenderer\"");

    GsComponentId missing = 0;
    SCRIPT_CHECK(t, !api->component_get(boxRaw, "NoSuchComponent", &missing));
    SCRIPT_CHECK(t, !api->component_get(0, "SpriteRenderer", &missing));
    SCRIPT_CHECK(t, !api->component_is_valid(0));
    SCRIPT_CHECK(t, api->component_get_type(0) == nullptr);
    SCRIPT_CHECK(t, api->component_get_entity(0) == 0);
    SCRIPT_CHECK(t, api->component_get_field(0, "layer") == nullptr);
    SCRIPT_CHECK(t, !api->component_set_field(0, "layer", "1"));

    // Rigidbody2D / UIImage 走同一通用协议（ToJson/FromJson）。
    GsComponentId rigidHandle = 0;
    SCRIPT_CHECK(t, api->component_get(boxRaw, "Rigidbody2D", &rigidHandle) &&
                        rigidHandle != 0 && rigidHandle != spriteHandle);
    SCRIPT_CHECK(t, api->component_set_field(rigidHandle, "gravityScale", "2.5"));
    SCRIPT_CHECK(t, Approx(rigid.gravityScale, 2.5f));
    SCRIPT_CHECK(t, api->component_set_field(rigidHandle, "bodyType", "\"kinematic\""));
    SCRIPT_CHECK(t, rigid.type == Rigidbody2D::Type::Kinematic);
    GsComponentId uiHandle = 0;
    SCRIPT_CHECK(t, api->component_get(boxRaw, "UIImage", &uiHandle) && uiHandle != 0);
    SCRIPT_CHECK(t, api->component_set_field(uiHandle, "color", "[1,0,0,1]"));
    SCRIPT_CHECK(t, Approx(image.color.r, 1.0f) && Approx(image.color.g, 0.0f) &&
                        Approx(image.color.b, 0.0f));

    // 同一 (实体, 类型) 句柄稳定；实体销毁后句柄失效。
    GsComponentId again = 0;
    SCRIPT_CHECK(t, api->component_get(boxRaw, "SpriteRenderer", &again) &&
                        again == spriteHandle);
    system.RequestDestroy(box.id);
    scene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, !api->component_is_valid(spriteHandle));
    SCRIPT_CHECK(t, api->component_get_type(spriteHandle) == nullptr);
    SCRIPT_CHECK(t, api->component_get_entity(spriteHandle) == 0);
    SCRIPT_CHECK(t, api->component_get_field(spriteHandle, "layer") == nullptr);
    SCRIPT_CHECK(t, !api->component_set_field(spriteHandle, "layer", "1"));
    system.ResetSceneState();
}

// S5 托管包装：EntityRef.GetComponent<T> / 通用 ComponentRef / 强类型读写。
void TestS5ManagedComponentProbe(IScriptHost& host, TestContext& t, LogCapture& capture) {
    auto& system = ScriptSystem::Instance();
    system.ResetSceneState();
    capture.lines.clear();
    system.SetHost(&host);

    Scene scene("s5_probe");
    Entity& box = scene.CreateEntity("Box");
    auto& sprite = box.Add<SpriteRenderer>();
    sprite.color = {1.0f, 0.5f, 0.25f, 1.0f};
    sprite.size = {32.0f, 16.0f};
    sprite.layer = 2;
    auto& rigid = box.Add<Rigidbody2D>();
    rigid.gravityScale = 1.0f;
    auto& image = box.Add<gs::gui::UIImage>();
    image.color = {1.0f, 1.0f, 1.0f, 1.0f};
    Entity& probe = scene.CreateEntity("Probe");
    auto script = std::make_unique<ScriptComponent>("ComponentProbe");
    script->SetFields(nlohmann::json{{"targetName", "Box"}});
    probe.Add(std::move(script));

    scene.Update(1.0f / 60.0f);
    SCRIPT_CHECK(t, HasLog(capture, "ComponentProbe:sprite=True"));
    SCRIPT_CHECK(t, HasLog(capture, "ComponentProbe:color=1,0.5,0.25,1:size=32,16:layer=2"));
    SCRIPT_CHECK(t, HasLog(capture, "ComponentProbe:after=0.25,0.5,0.75:layer=7:size=64,32"));
    SCRIPT_CHECK(t, HasLog(capture, "ComponentProbe:rigid=True"));
    SCRIPT_CHECK(t, HasLog(capture, "ComponentProbe:gravity=1->2.5"));
    SCRIPT_CHECK(t, HasLog(capture, "ComponentProbe:ui=True"));
    SCRIPT_CHECK(t, HasLog(capture, "ComponentProbe:uiColor=1,1,1->1,0"));
    SCRIPT_CHECK(t, HasLog(capture, "ComponentProbe:missing=True"));
    SCRIPT_CHECK(t, HasLog(capture, "ComponentProbe:generic=SpriteRenderer:layer=9:set=True"));
    SCRIPT_CHECK(t, Approx(sprite.color.r, 0.25f) && Approx(sprite.color.g, 0.5f) &&
                        Approx(sprite.color.b, 0.75f));
    SCRIPT_CHECK(t, Approx(sprite.size.x, 64.0f) && Approx(sprite.size.y, 32.0f));
    SCRIPT_CHECK(t, sprite.layer == 9);
    SCRIPT_CHECK(t, Approx(rigid.gravityScale, 2.5f));
    SCRIPT_CHECK(t, Approx(image.color.r, 1.0f) && Approx(image.color.g, 0.0f) &&
                        Approx(image.color.b, 0.0f));
    system.ResetSceneState();
}

void TestS3HostSuite(TestContext& t) {
    const std::string skip = ReadEnvString("GS_SCRIPT_SKIP_HOST_TEST");
    if (!skip.empty()) {
        std::printf("[ScriptSelfTest] S3 宿主集成档已跳过（GS_SCRIPT_SKIP_HOST_TEST=%s）\n",
                    skip.c_str());
        return;
    }
    const std::string fixture = FindFixtureDll();
    SCRIPT_CHECK(t, !fixture.empty());
    if (fixture.empty()) {
        return;
    }

    std::unique_ptr<IScriptHost> host = CreateDefaultScriptHost();
    SCRIPT_CHECK(t, host != nullptr);
    if (!host) {
        return;
    }
    const bool initOk = host->Initialize();
    SCRIPT_CHECK(t, initOk);
    if (!initOk) {
        return;
    }
    SCRIPT_CHECK(t, host->LoadScriptAssembly(fixture));

    LogCapture capture;
    Log::AddSink(&CaptureSink, &capture);

    TestS3FieldSerialization(*host, t, capture);
    TestS3OrderAndLifecycle(*host, t, capture);
    TestS3FaultIsolation(*host, t, capture);
    TestS3SafePointDestroy(*host, t, capture);
    TestS3NativeApi(*host, t, capture);
    TestS3ManagedApiProbe(*host, t, capture);
    TestS3PlayRollback(*host, t, capture);
    TestS4SchemaAndReload(*host, fixture, t, capture);
    TestS4RuntimeFields(*host, fixture, t);
    TestS5ComponentAccess(*host, t);
    TestS5ManagedComponentProbe(*host, t, capture);

    Log::RemoveSink(&CaptureSink, &capture);
    ScriptSystem::Instance().SetHost(nullptr);
    host->Shutdown();
}

void TestExistingScenesDeterministic(TestContext& t) {
    const std::string scenesDir = AssetPaths::PathOf("scenes");
    SCRIPT_CHECK(t, !scenesDir.empty());
    const auto entries = FileSystem::ListDirectory(scenesDir);
    SCRIPT_CHECK(t, entries.has_value());
    if (!entries.has_value()) {
        return;
    }
    int sceneCount = 0;
    for (const auto& entry : *entries) {
        if (entry.isDirectory || entry.name.size() < 6 ||
            entry.name.compare(entry.name.size() - 6, 6, ".scene") != 0) {
            continue;
        }
        ++sceneCount;
        const std::string path = scenesDir + "/" + entry.name;
        const auto text = FileSystem::ReadText(path);
        SCRIPT_CHECK(t, text.has_value());
        if (!text.has_value()) {
            continue;
        }
        Scene scene;
        std::string error;
        const bool loaded = SceneSerializer::LoadFromString(scene, *text, &error);
        SCRIPT_CHECK(t, loaded);
        if (!loaded) {
            continue;
        }
        const std::string first = SceneSerializer::SaveToString(scene);
        SCRIPT_CHECK(t, first == SceneSerializer::SaveToString(scene));
        Scene reloaded;
        SCRIPT_CHECK(t, SceneSerializer::LoadFromString(reloaded, first, &error));
        SCRIPT_CHECK(t, SceneSerializer::SaveToString(reloaded) == first);
    }
    SCRIPT_CHECK(t, sceneCount >= 1);
}

} // namespace

int RunScriptSelfTest() {
    TestContext t;
    std::printf("[ScriptSelfTest] begin\n");
    TestEmptyHostUpdateNoSideEffect(t);
    TestHookWiringWithHost(t);
    TestSerializationRoundTrip(t);
    TestFromJsonValidation(t);
    TestUnknownScriptSkipped(t);
    TestMultipleScriptsAndDedup(t);
    TestPendingQueueAndReset(t);
    TestApiTableSkeleton(t);
    TestS2HostRoundTrip(t);
    TestS3UndoRedoScriptFields(t);
    TestS4DynamicRegistration(t);
    TestS4HotReloadLogic(t);
    TestS4RealBuildChain(t);
    TestS3HostSuite(t);
    TestExistingScenesDeterministic(t);
    std::printf("[ScriptSelfTest] checks=%d failures=%d\n", t.checks, t.failures);
    return t.failures;
}

} // namespace gs::editor

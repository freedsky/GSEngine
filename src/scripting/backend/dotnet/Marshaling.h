#pragma once

#include <string>
#include <vector>

#include "core/Types.h"
#include "scripting/IScriptHost.h"

namespace gs {

// ---- 托管入口函数指针类型（[UnmanagedCallersOnly]）---------------------------
// x64 下平台默认调用约定一致；指针由 hostfxr 的 load_assembly_and_get_function_pointer 解析。
using GsRuntimeInitFn = int (*)(const void* apiTable, void* reserved);
using GsRuntimeShutdownFn = int (*)();
using GsRuntimeLoadAssemblyFn = int (*)(const char* assemblyPathUtf8);
using GsRuntimeUnloadAssemblyFn = int (*)();
using GsRuntimeGetTypeCountFn = int (*)();
using GsRuntimeGetTypeNameFn = const char* (*)(int index);
using GsRuntimeGetExecutionOrderFn = int (*)(const char* scriptNameUtf8);
using GsRuntimeGetFieldSchemaFn = const char* (*)(const char* scriptNameUtf8);
using GsRuntimeSetFieldsFn = int (*)(void* handle, const char* jsonUtf8);
using GsRuntimeCreateInstanceFn = void* (*)(const char* scriptNameUtf8, const char* jsonUtf8,
                                            u64 entityId, int execOrder, int entityOrder,
                                            int componentOrder);
using GsRuntimeInvokeLifecycleFn = int (*)(void* gcHandle, int phase, float deltaSeconds);
using GsRuntimeTickFn = int (*)(float deltaSeconds);
using GsRuntimeLateUpdateFn = int (*)(float deltaSeconds);
using GsRuntimeSettleFn = int (*)();
using GsRuntimeSetInstanceActiveFn = int (*)(void* gcHandle, int active);
using GsRuntimeExportJsonFn = const char* (*)(void* gcHandle);
using GsRuntimeDestroyInstanceFn = int (*)(void* gcHandle);
using GsRuntimeGetInstanceCountFn = int (*)();
using GsRuntimeIsAssemblyAliveFn = int (*)();

struct ManagedEntryPoints {
    GsRuntimeInitFn Init = nullptr;
    GsRuntimeShutdownFn Shutdown = nullptr;
    GsRuntimeLoadAssemblyFn LoadAssembly = nullptr;
    GsRuntimeUnloadAssemblyFn UnloadAssembly = nullptr;
    GsRuntimeGetTypeCountFn GetTypeCount = nullptr;
    GsRuntimeGetTypeNameFn GetTypeName = nullptr;
    GsRuntimeGetExecutionOrderFn GetExecutionOrder = nullptr;
    GsRuntimeGetFieldSchemaFn GetFieldSchema = nullptr;
    GsRuntimeSetFieldsFn SetFields = nullptr;
    GsRuntimeCreateInstanceFn CreateInstance = nullptr;
    GsRuntimeInvokeLifecycleFn InvokeLifecycle = nullptr;
    GsRuntimeTickFn Tick = nullptr;
    GsRuntimeLateUpdateFn LateUpdate = nullptr;
    GsRuntimeSettleFn Settle = nullptr;
    GsRuntimeSetInstanceActiveFn SetInstanceActive = nullptr;
    GsRuntimeExportJsonFn ExportJson = nullptr;
    GsRuntimeDestroyInstanceFn DestroyInstance = nullptr;
    GsRuntimeGetInstanceCountFn GetInstanceCount = nullptr;
    GsRuntimeIsAssemblyAliveFn IsAssemblyAlive = nullptr;

    [[nodiscard]] bool Complete() const noexcept;
};

// 复制托管侧当帧有效的 UTF-8 字符串（空指针 → 空串）。
[[nodiscard]] std::string CopyUtf8(const char* text);

// 不透明实例句柄表：u64 = (slotIndex + 1) << 32 | generation。
// 世代守卫旧句柄（防悬空）；槽位 LIFO 复用。
class ScriptHandleTable {
public:
    u64 Add(void* gcHandle);
    [[nodiscard]] void* Resolve(u64 handle) const noexcept;
    // 移除并返回原 gcHandle（无效句柄返回 nullptr）。
    void* Remove(u64 handle) noexcept;
    [[nodiscard]] usize Size() const noexcept { return m_Alive; }
    void Clear() noexcept;

    template <class F>
    void ForEach(F&& fn) const {
        for (const Slot& slot : m_Slots) {
            if (slot.gcHandle != nullptr) {
                fn(slot.gcHandle);
            }
        }
    }

private:
    struct Slot {
        void* gcHandle = nullptr;
        u32 generation = 0;
    };
    std::vector<Slot> m_Slots;
    std::vector<u32> m_Free;
    usize m_Alive = 0;
};

} // namespace gs

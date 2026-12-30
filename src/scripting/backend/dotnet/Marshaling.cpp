#include "scripting/backend/dotnet/Marshaling.h"

namespace gs {

bool ManagedEntryPoints::Complete() const noexcept {
    return Init != nullptr && Shutdown != nullptr && LoadAssembly != nullptr &&
           UnloadAssembly != nullptr && GetTypeCount != nullptr && GetTypeName != nullptr &&
           GetExecutionOrder != nullptr && GetFieldSchema != nullptr && SetFields != nullptr &&
           CreateInstance != nullptr &&
           InvokeLifecycle != nullptr && Tick != nullptr && LateUpdate != nullptr &&
           Settle != nullptr && SetInstanceActive != nullptr && ExportJson != nullptr &&
           DestroyInstance != nullptr && GetInstanceCount != nullptr &&
           IsAssemblyAlive != nullptr;
}

std::string CopyUtf8(const char* text) {
    return text != nullptr ? std::string{text} : std::string{};
}

u64 ScriptHandleTable::Add(void* gcHandle) {
    if (gcHandle == nullptr) {
        return 0;
    }
    u32 index = 0;
    if (!m_Free.empty()) {
        index = m_Free.back();
        m_Free.pop_back();
        Slot& slot = m_Slots[index];
        slot.gcHandle = gcHandle;
        slot.generation = (slot.generation == 0xFFFFFFFFu) ? 1u : slot.generation + 1u;
    } else {
        index = static_cast<u32>(m_Slots.size());
        Slot slot;
        slot.gcHandle = gcHandle;
        slot.generation = 1;
        m_Slots.push_back(slot);
    }
    ++m_Alive;
    return (static_cast<u64>(index + 1) << 32) | static_cast<u64>(m_Slots[index].generation);
}

void* ScriptHandleTable::Resolve(u64 handle) const noexcept {
    const u32 encodedIndex = static_cast<u32>(handle >> 32);
    if (encodedIndex == 0) {
        return nullptr;
    }
    const u32 index = encodedIndex - 1;
    if (index >= m_Slots.size()) {
        return nullptr;
    }
    const Slot& slot = m_Slots[index];
    if (slot.gcHandle == nullptr || slot.generation != static_cast<u32>(handle & 0xFFFFFFFFu)) {
        return nullptr;
    }
    return slot.gcHandle;
}

void* ScriptHandleTable::Remove(u64 handle) noexcept {
    const u32 encodedIndex = static_cast<u32>(handle >> 32);
    if (encodedIndex == 0) {
        return nullptr;
    }
    const u32 index = encodedIndex - 1;
    if (index >= m_Slots.size()) {
        return nullptr;
    }
    Slot& slot = m_Slots[index];
    if (slot.gcHandle == nullptr || slot.generation != static_cast<u32>(handle & 0xFFFFFFFFu)) {
        return nullptr;
    }
    void* gcHandle = slot.gcHandle;
    slot.gcHandle = nullptr;
    m_Free.push_back(index);
    --m_Alive;
    return gcHandle;
}

void ScriptHandleTable::Clear() noexcept {
    for (Slot& slot : m_Slots) {
        slot.gcHandle = nullptr;
    }
    m_Free.clear();
    m_Alive = 0;
}

} // namespace gs

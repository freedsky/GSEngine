#pragma once

// ---- 世界数据小端字节编解码辅助（CellPackage / TerrainPatch 共用）-------------
// 纯字节读写，不解释语义、不做边界检查（调用方在解码前自行校验长度）。
// 仅 foundation/World 内部使用，不属于 SDK 公开头。

#include <cstring>
#include <vector>

#include "core/Types.h"

namespace gs::world_codec {

inline void AppendU16(std::vector<u8>& out, u16 value) {
    out.push_back(static_cast<u8>(value & 0xFFu));
    out.push_back(static_cast<u8>((value >> 8) & 0xFFu));
}

inline void AppendU32(std::vector<u8>& out, u32 value) {
    out.push_back(static_cast<u8>(value & 0xFFu));
    out.push_back(static_cast<u8>((value >> 8) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 16) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 24) & 0xFFu));
}

inline void AppendI32(std::vector<u8>& out, i32 value) {
    u32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    AppendU32(out, bits);
}

inline void AppendF32(std::vector<u8>& out, float value) {
    u32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    AppendU32(out, bits);
}

inline u16 ReadU16(const u8* p) {
    return static_cast<u16>(static_cast<u16>(p[0]) | (static_cast<u16>(p[1]) << 8));
}

inline u32 ReadU32(const u8* p) {
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

inline i32 ReadI32(const u8* p) {
    const u32 bits = ReadU32(p);
    i32 value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

inline float ReadF32(const u8* p) {
    const u32 bits = ReadU32(p);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

} // namespace gs::world_codec

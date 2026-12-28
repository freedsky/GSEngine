#include "foundation/World/CellPackage.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

#include "core/Log.h"
#include "foundation/World/WorldByteCodec.h"

namespace gs {
namespace {

using namespace world_codec;

constexpr char kMagic[4] = {'G', 'S', 'C', 'P'};

} // namespace

const CellSegment* CellPackage::Find(CellSegmentType type) const noexcept {
    for (const auto& seg : segments) {
        if (seg.type == type) {
            return &seg;
        }
    }
    return nullptr;
}

CellSegment* CellPackage::Find(CellSegmentType type) noexcept {
    for (auto& seg : segments) {
        if (seg.type == type) {
            return &seg;
        }
    }
    return nullptr;
}

void CellPackage::SetSegment(CellSegmentType type, std::vector<u8> payload) {
    if (CellSegment* existing = Find(type); existing != nullptr) {
        existing->payload = std::move(payload);
        return;
    }
    CellSegment seg;
    seg.type = type;
    seg.payload = std::move(payload);
    segments.push_back(std::move(seg));
}

std::vector<u8> CellPackage::Encode() const {
    if (segments.size() > kMaxSegments) {
        GS_LOG_ERROR("GSCP 编码失败: 段数 {} 超过上限 {}", segments.size(), kMaxSegments);
        return {};
    }

    // 规范编码：段按类型升序，同类型只允许一段；类型未知直接拒绝（保证产物可被解码）。
    std::vector<const CellSegment*> sorted;
    sorted.reserve(segments.size());
    for (const CellSegment& seg : segments) {
        sorted.push_back(&seg);
    }
    std::sort(sorted.begin(), sorted.end(), [](const CellSegment* a, const CellSegment* b) {
        return static_cast<u16>(a->type) < static_cast<u16>(b->type);
    });
    for (usize i = 0; i < sorted.size(); ++i) {
        if (!IsKnownCellSegmentType(static_cast<u16>(sorted[i]->type))) {
            GS_LOG_ERROR("GSCP 编码失败: 段类型 {} 未知", static_cast<u16>(sorted[i]->type));
            return {};
        }
        if (i > 0 && sorted[i]->type == sorted[i - 1]->type) {
            GS_LOG_ERROR("GSCP 编码失败: 段类型 {} 重复", CellSegmentTypeName(sorted[i]->type));
            return {};
        }
    }

    struct Placement {
        u32 offset = 0;
        u32 size = 0;
    };
    std::vector<Placement> placements;
    placements.reserve(sorted.size());
    u64 cursor = kHeaderSize + kSegmentEntrySize * static_cast<u64>(sorted.size());
    for (const CellSegment* seg : sorted) {
        cursor = (cursor + 3ull) & ~3ull; // 每段起始 4 字节对齐
        if (cursor + seg->payload.size() > 0xFFFFFFFFull) {
            GS_LOG_ERROR("GSCP 编码失败: 包总大小超过 4 GiB");
            return {};
        }
        placements.push_back(Placement{static_cast<u32>(cursor),
                                       static_cast<u32>(seg->payload.size())});
        cursor += seg->payload.size();
    }

    std::vector<u8> out;
    out.reserve(static_cast<usize>(cursor));
    out.insert(out.end(), kMagic, kMagic + 4);
    AppendU16(out, kVersion);
    out.push_back(kCompressNone); // compress
    out.push_back(0);             // reserved
    AppendI32(out, coord.x);
    AppendI32(out, coord.y);
    AppendF32(out, boundsMin.x);
    AppendF32(out, boundsMin.y);
    AppendF32(out, boundsMax.x);
    AppendF32(out, boundsMax.y);
    AppendU32(out, static_cast<u32>(sorted.size()));
    for (usize i = 0; i < sorted.size(); ++i) {
        AppendU16(out, static_cast<u16>(sorted[i]->type));
        AppendU16(out, 0); // flags
        AppendU32(out, placements[i].offset);
        AppendU32(out, placements[i].size);
        AppendU32(out, 0); // reserved
    }
    out.resize(static_cast<usize>(cursor), 0); // 对齐填充字节为 0
    for (usize i = 0; i < sorted.size(); ++i) {
        if (placements[i].size > 0) {
            std::memcpy(out.data() + placements[i].offset, sorted[i]->payload.data(),
                        placements[i].size);
        }
    }
    return out;
}

bool CellPackage::Decode(const u8* data, usize size, CellPackage& out, std::string* error) {
    const auto fail = [error](std::string reason) {
        GS_LOG_ERROR("GSCP 包解码失败: {}", reason);
        if (error != nullptr) {
            *error = std::move(reason);
        }
        return false;
    };
    if (error != nullptr) {
        error->clear();
    }
    if (data == nullptr || size < kHeaderSize) {
        return fail("数据过短（不足 36 字节头）");
    }
    if (std::memcmp(data, kMagic, 4) != 0) {
        return fail("magic 不是 GSCP");
    }
    const u16 version = ReadU16(data + 4);
    if (version != kVersion) {
        return fail("不认识的 GSCP 版本 " + std::to_string(version) + "（本引擎支持 " +
                    std::to_string(kVersion) + "）");
    }
    if (data[6] != kCompressNone) {
        return fail("不支持的 compress=" + std::to_string(data[6]) + "（M16 约定恒 0）");
    }
    if (data[7] != 0) {
        return fail("头保留字节非 0");
    }

    const i32 cellX = ReadI32(data + 8);
    const i32 cellY = ReadI32(data + 12);
    const float minX = ReadF32(data + 16);
    const float minZ = ReadF32(data + 20);
    const float maxX = ReadF32(data + 24);
    const float maxZ = ReadF32(data + 28);
    if (!std::isfinite(minX) || !std::isfinite(minZ) || !std::isfinite(maxX) ||
        !std::isfinite(maxZ)) {
        return fail("bbox 含非有限数");
    }
    if (minX > maxX || minZ > maxZ) {
        return fail("bbox 非法（min > max）");
    }

    const u32 segCount = ReadU32(data + 32);
    if (segCount > kMaxSegments) {
        return fail("段数 " + std::to_string(segCount) + " 超过上限 " +
                    std::to_string(kMaxSegments));
    }
    const usize tableEnd = kHeaderSize + static_cast<usize>(segCount) * kSegmentEntrySize;
    if (tableEnd > size) {
        return fail("段表截断（数据 " + std::to_string(size) + " 字节，至少需要 " +
                    std::to_string(tableEnd) + "）");
    }

    CellPackage pkg;
    pkg.coord = CellCoord{static_cast<int>(cellX), static_cast<int>(cellY)};
    pkg.boundsMin = glm::vec2{minX, minZ};
    pkg.boundsMax = glm::vec2{maxX, maxZ};
    pkg.segments.reserve(segCount);

    bool seenType[5] = {false, false, false, false, false};
    struct Interval {
        usize begin;
        usize end;
    };
    std::vector<Interval> intervals;
    intervals.reserve(segCount);
    for (u32 i = 0; i < segCount; ++i) {
        const u8* entry = data + kHeaderSize + static_cast<usize>(i) * kSegmentEntrySize;
        const u16 rawType = ReadU16(entry + 0);
        const u16 flags = ReadU16(entry + 2);
        const u32 offset = ReadU32(entry + 4);
        const u32 segSize = ReadU32(entry + 8);
        const u32 reserved = ReadU32(entry + 12);
        if (flags != 0) {
            return fail("段 " + std::to_string(i) + " 的 flags 非 0");
        }
        if (reserved != 0) {
            return fail("段 " + std::to_string(i) + " 的 reserved 非 0");
        }
        if (!IsKnownCellSegmentType(rawType)) {
            return fail("段 " + std::to_string(i) + " 的类型 " + std::to_string(rawType) +
                        " 未知");
        }
        if (seenType[rawType]) {
            return fail("段类型 " + std::to_string(rawType) + " 重复");
        }
        seenType[rawType] = true;
        if (static_cast<usize>(offset) < tableEnd) {
            return fail("段 " + std::to_string(i) + " 的 offset 落在段表内");
        }
        if (static_cast<usize>(offset) > size) {
            return fail("段 " + std::to_string(i) + " 的 offset 越界");
        }
        if (static_cast<usize>(segSize) > size - static_cast<usize>(offset)) {
            return fail("段 " + std::to_string(i) + " 的负载越界");
        }
        const usize begin = offset;
        const usize end = begin + segSize;
        if (segSize > 0) {
            for (const Interval& iv : intervals) {
                if (begin < iv.end && iv.begin < end) {
                    return fail("段负载区间重叠");
                }
            }
            intervals.push_back(Interval{begin, end});
        }
        CellSegment seg;
        seg.type = static_cast<CellSegmentType>(rawType);
        seg.payload.assign(data + begin, data + end);
        pkg.segments.push_back(std::move(seg));
    }

    out = std::move(pkg);
    return true;
}

bool CellPackage::Decode(const std::vector<u8>& bytes, CellPackage& out, std::string* error) {
    return Decode(bytes.data(), bytes.size(), out, error);
}

} // namespace gs

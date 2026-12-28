#include "editor/core/WorldSelfTest.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "core/Log.h"
#include "foundation/World/CellPackage.h"
#include "foundation/World/WorldIndex.h"
#include "foundation/World/WorldLayout.h"
#include "framework/AmbientLight.h"
#include "framework/Animator.h"
#include "framework/Camera.h"
#include "framework/Components.h"
#include "framework/Light.h"
#include "framework/MeshRenderer.h"
#include "framework/Rotator.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

using Json = nlohmann::json;

int g_SinkErrors = 0;
int g_SinkWarns = 0;

void SelfTestSink(void* /*user*/, LogLevel level, std::string_view /*message*/) {
    if (level == LogLevel::Error || level == LogLevel::Fatal) {
        ++g_SinkErrors;
    } else if (level == LogLevel::Warn) {
        ++g_SinkWarns;
    }
}

struct TestContext {
    int checks = 0;
    int failures = 0;

    void Check(bool ok, const char* what, int line) {
        ++checks;
        if (!ok) {
            ++failures;
            std::printf("[WorldSelfTest] FAIL (line %d): %s\n", line, what);
        }
    }
};

#define WT_CHECK(ctx, ...) \
    (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

// ---- WorldLayout -------------------------------------------------------------

void RunLayoutTests(TestContext& t) {
    WT_CHECK(t, WorldAxisToCell(0.0f) == 0);
    WT_CHECK(t, WorldAxisToCell(15.999f) == 0);
    WT_CHECK(t, WorldAxisToCell(16.0f) == 1);
    WT_CHECK(t, WorldAxisToCell(-0.001f) == -1);
    WT_CHECK(t, WorldAxisToCell(-16.0f) == -1);
    WT_CHECK(t, WorldAxisToCell(-16.001f) == -2);
    WT_CHECK(t, WorldToCell(glm::vec3{15.5f, 999.0f, -16.2f}) == CellCoord{0, -2});
    WT_CHECK(t, WorldToCell(-32.0f, 32.0f) == CellCoord{-2, 2});

    const glm::vec3 origin = CellOrigin(CellCoord{-1, 2});
    WT_CHECK(t, origin.x == -16.0f && origin.y == 0.0f && origin.z == 32.0f);
    const glm::vec2 minXZ = CellMinXZ(CellCoord{1, 2});
    const glm::vec2 maxXZ = CellMaxXZ(CellCoord{1, 2});
    WT_CHECK(t, minXZ.x == 16.0f && minXZ.y == 32.0f);
    WT_CHECK(t, maxXZ.x == 32.0f && maxXZ.y == 48.0f);

    const float nan = std::numeric_limits<float>::quiet_NaN();
    WT_CHECK(t, WorldAxisToCell(nan) == 0);
    WT_CHECK(t, WorldAxisToCell(1.0e9f) == kWorldCellCoordLimit);
    WT_CHECK(t, WorldAxisToCell(-1.0e9f) == -kWorldCellCoordLimit);

    WT_CHECK(t, CellRingDistance(CellCoord{0, 0}, CellCoord{3, -4}) == 4);
    WT_CHECK(t, CellRingDistance(CellCoord{-2, 5}, CellCoord{-2, 5}) == 0);
    WT_CHECK(t, !(CellCoord{1, 2} == CellCoord{2, 1}));
    WT_CHECK(t, CellCoord{1, 2} != CellCoord{2, 1});
    WT_CHECK(t, CellCoord{1, 2} < CellCoord{0, 3}); // 先 y 后 x
    WT_CHECK(t, CellCoord{0, 1} < CellCoord{1, 1});
}

// ---- WorldIndex --------------------------------------------------------------

WorldIndex MakeSampleIndex() {
    WorldIndex index;
    index.name = "world_selftest";
    index.cells.push_back(MakeWorldCellEntry(CellCoord{0, 0}));
    index.cells.push_back(MakeWorldCellEntry(CellCoord{-2, 3}, "cells/custom.gsc"));
    index.cells.push_back(MakeWorldCellEntry(CellCoord{1, -1}));
    return index;
}

void RunWorldIndexTests(TestContext& t) {
    // 往返逐字段等 + 规范排序 + 确定性。
    const WorldIndex sample = MakeSampleIndex();
    const std::string text = sample.ToJson();
    WT_CHECK(t, text == sample.ToJson());

    WorldIndex parsed;
    std::string error = "sentinel";
    WT_CHECK(t, WorldIndex::Parse(text, parsed, &error));
    WT_CHECK(t, error.empty());
    WT_CHECK(t, parsed.version == WorldIndex::kVersion);
    WT_CHECK(t, parsed.cellSize == kWorldCellSize);
    WT_CHECK(t, parsed.name == sample.name);
    WT_CHECK(t, parsed.CellCount() == 3);
    // 排序口径：先 y 后 x → (1,-1) y=-1、(0,0) y=0、(-2,3) y=3。
    WT_CHECK(t, parsed.cells[0].coord == CellCoord{1, -1});
    WT_CHECK(t, parsed.cells[1].coord == CellCoord{0, 0});
    WT_CHECK(t, parsed.cells[2].coord == CellCoord{-2, 3});
    WT_CHECK(t, parsed.cells[2].package == "cells/custom.gsc");
    bool fieldsEqual = true;
    for (const WorldCellEntry& entry : sample.cells) {
        const WorldCellEntry* found = parsed.Find(entry.coord);
        fieldsEqual = fieldsEqual && found != nullptr && found->package == entry.package &&
                      found->boundsMin == entry.boundsMin && found->boundsMax == entry.boundsMax;
    }
    WT_CHECK(t, fieldsEqual);
    WT_CHECK(t, parsed.Contains(CellCoord{0, 0}));
    WT_CHECK(t, !parsed.Contains(CellCoord{9, 9}));
    WT_CHECK(t, parsed.Find(CellCoord{9, 9}) == nullptr);
    WT_CHECK(t, parsed.ToJson() == text);

    // 非法值钳制/回落默认（可容错字段）+ WARN，不拒载。
    const char* clampText = R"JSON({
  "version": 1,
  "cellSize": 32.0,
  "name": 123,
  "cells": [
    { "x": 0, "y": 0, "package": "cells\\c_0_0.gsc",
      "bbox": { "min": [5.0, 2.0], "max": [1.0, 4.0] } },
    { "x": 0, "y": 0, "package": "cells/dup.gsc" },
    { "x": 1.5, "y": 0 },
    { "x": 999999999, "y": -999999999, "package": "../evil.gsc" },
    { "y": 2 },
    "not an object",
    { "x": 3, "y": 4, "package": "" },
    { "x": 5, "y": -6, "bbox": { "min": [0.0, "bad"], "max": [3.0, 4.0] } }
  ]
})JSON";
    WorldIndex clamped;
    error = "sentinel";
    WT_CHECK(t, WorldIndex::Parse(clampText, clamped, &error));
    WT_CHECK(t, error.empty());
    WT_CHECK(t, clamped.cellSize == kWorldCellSize);
    WT_CHECK(t, clamped.name.empty());
    WT_CHECK(t, clamped.CellCount() == 4);

    const CellCoord clampedCoord{kWorldCellCoordLimit, -kWorldCellCoordLimit};
    const WorldCellEntry* clampedEntry = clamped.Find(clampedCoord);
    WT_CHECK(t, clampedEntry != nullptr &&
                   clampedEntry->package == WorldIndex::DefaultPackagePath(clampedCoord));
    WT_CHECK(t, clampedEntry != nullptr && clampedEntry->boundsMin == CellMinXZ(clampedCoord) &&
                   clampedEntry->boundsMax == CellMaxXZ(clampedCoord));

    // 写出规范排序：按 (y, x) → y=-limit 的条目排最前。
    {
        const Json written = Json::parse(clamped.ToJson(), nullptr, false);
        WT_CHECK(t, !written.is_discarded() && written["cells"].is_array() &&
                       written["cells"].size() == 4);
        WT_CHECK(t, !written.is_discarded() && written["cells"].size() == 4 &&
                       written["cells"][0]["x"].get<int>() == kWorldCellCoordLimit &&
                       written["cells"][0]["y"].get<int>() == -kWorldCellCoordLimit);
    }

    const WorldCellEntry* originEntry = clamped.Find(CellCoord{0, 0});
    WT_CHECK(t, originEntry != nullptr && originEntry->package == "cells/c_0_0.gsc");
    WT_CHECK(t, originEntry != nullptr && originEntry->boundsMin.x == 1.0f &&
                   originEntry->boundsMin.y == 2.0f && originEntry->boundsMax.x == 5.0f &&
                   originEntry->boundsMax.y == 4.0f);

    const WorldCellEntry* threeFour = clamped.Find(CellCoord{3, 4});
    WT_CHECK(t, threeFour != nullptr && threeFour->package == "cells/c_3_4.gsc");
    WT_CHECK(t, threeFour != nullptr && threeFour->boundsMin == CellMinXZ(CellCoord{3, 4}) &&
                   threeFour->boundsMax == CellMaxXZ(CellCoord{3, 4}));

    const WorldCellEntry* fiveNegSix = clamped.Find(CellCoord{5, -6});
    WT_CHECK(t, fiveNegSix != nullptr && fiveNegSix->package == "cells/c_5_-6.gsc");
    WT_CHECK(t, fiveNegSix != nullptr && fiveNegSix->boundsMin == CellMinXZ(CellCoord{5, -6}) &&
                   fiveNegSix->boundsMax == CellMaxXZ(CellCoord{5, -6}));

    WT_CHECK(t, clamped.Find(CellCoord{1, 0}) == nullptr); // 1.5 跳过
    WT_CHECK(t, clamped.Find(CellCoord{0, 2}) == nullptr); // 缺 x 跳过

    // cells 为空的合法清单：替换调用方原值（不是保留 sentinel）。
    WorldIndex emptyIndex;
    emptyIndex.name = "sentinel";
    emptyIndex.cells.push_back(MakeWorldCellEntry(CellCoord{7, 7}));
    WT_CHECK(t, WorldIndex::Parse(R"({"version":1,"cells":[]})", emptyIndex, &error));
    WT_CHECK(t, emptyIndex.CellCount() == 0);
    WT_CHECK(t, emptyIndex.cellSize == kWorldCellSize);
    WT_CHECK(t, emptyIndex.name.empty());

    // 坏文档：拒载 + error + out 保持原样。
    const char* badDocs[] = {
        "{ not json",
        "[]",
        "{}",
        R"({"version":2,"cells":[]})",
        R"({"version":1})",
        R"({"version":1,"cells":{}})",
    };
    bool badAllRejected = true;
    for (const char* bad : badDocs) {
        WorldIndex sentinel;
        sentinel.name = "sentinel";
        sentinel.cells.push_back(MakeWorldCellEntry(CellCoord{7, 7}));
        std::string badError = "sentinel";
        const bool ok = WorldIndex::Parse(bad, sentinel, &badError);
        badAllRejected = badAllRejected && !ok && !badError.empty() &&
                         sentinel.name == "sentinel" && sentinel.CellCount() == 1 &&
                         sentinel.cells[0].coord == CellCoord{7, 7};
    }
    WT_CHECK(t, badAllRejected);

    // 文本文件往返（含中文路径，验证 UTF-8 路径经 FileSystem 落盘）。
    const std::string path = "world_selftest_世界.world";
    (void)FileSystem::RemoveFile(path);
    WT_CHECK(t, sample.Save(path));
    WT_CHECK(t, FileSystem::Exists(path));
    WorldIndex loaded;
    error = "sentinel";
    WT_CHECK(t, WorldIndex::Load(path, loaded, &error));
    WT_CHECK(t, error.empty());
    WT_CHECK(t, loaded.ToJson() == text);
    WT_CHECK(t, FileSystem::RemoveFile(path));
    WT_CHECK(t, !FileSystem::Exists(path));

    // 不存在的目录：Save 失败返回 false；Load 失败返回 false + error。
    WorldIndex readMissing;
    error = "sentinel";
    WT_CHECK(t, !WorldIndex::Load("world_selftest_missing_dir/none.world", readMissing, &error));
    WT_CHECK(t, !error.empty());
    WT_CHECK(t, !sample.Save("world_selftest_missing_dir/nested/a.world"));
}

// ---- CellPackage -------------------------------------------------------------

constexpr usize kHeaderSize = CellPackage::kHeaderSize;
constexpr usize kEntrySize = CellPackage::kSegmentEntrySize;

void PatchU16(std::vector<u8>& bytes, usize offset, u16 value) {
    bytes[offset] = static_cast<u8>(value & 0xFFu);
    bytes[offset + 1] = static_cast<u8>((value >> 8) & 0xFFu);
}

void PatchU32(std::vector<u8>& bytes, usize offset, u32 value) {
    for (usize i = 0; i < 4; ++i) {
        bytes[offset + i] = static_cast<u8>((value >> (8 * i)) & 0xFFu);
    }
}

u32 ReadU32At(const std::vector<u8>& bytes, usize offset) {
    return static_cast<u32>(bytes[offset]) | (static_cast<u32>(bytes[offset + 1]) << 8) |
           (static_cast<u32>(bytes[offset + 2]) << 16) |
           (static_cast<u32>(bytes[offset + 3]) << 24);
}

CellPackage MakeSamplePackage() {
    CellPackage pkg;
    pkg.coord = CellCoord{2, -3};
    pkg.boundsMin = CellMinXZ(pkg.coord);
    pkg.boundsMax = CellMaxXZ(pkg.coord);

    // 故意乱序写入：编码应规范化按类型升序。
    pkg.SetSegment(CellSegmentType::Probes, std::vector<u8>{});
    std::vector<u8> terrain(1024 * 1024);
    for (usize i = 0; i < terrain.size(); ++i) {
        terrain[i] = static_cast<u8>((i * 31u + 7u) & 0xFFu);
    }
    pkg.SetSegment(CellSegmentType::Terrain, std::move(terrain));
    pkg.SetSegment(CellSegmentType::Lightmap, std::vector<u8>{1, 2, 3});
    const std::string entities = R"({"version":2,"entities":[]})";
    pkg.SetSegment(CellSegmentType::Entities,
                   std::vector<u8>(entities.begin(), entities.end()));
    return pkg;
}

void RunCellPackageTests(TestContext& t) {
    // 空段 / 大段（1 MiB）/ 预留段（Lightmap/Probes）往返。
    CellPackage pkg = MakeSamplePackage();
    const std::vector<u8> bytes = pkg.Encode();
    WT_CHECK(t, bytes.size() > 1024 * 1024);
    WT_CHECK(t, bytes == pkg.Encode());

    CellPackage decoded;
    std::string error = "sentinel";
    WT_CHECK(t, CellPackage::Decode(bytes, decoded, &error));
    WT_CHECK(t, error.empty());
    WT_CHECK(t, decoded.coord == CellCoord{2, -3});
    WT_CHECK(t, decoded.boundsMin == pkg.boundsMin && decoded.boundsMax == pkg.boundsMax);
    WT_CHECK(t, decoded.segments.size() == 4);
    WT_CHECK(t, decoded.segments[0].type == CellSegmentType::Entities);
    WT_CHECK(t, decoded.segments[1].type == CellSegmentType::Terrain);
    WT_CHECK(t, decoded.segments[2].type == CellSegmentType::Lightmap);
    WT_CHECK(t, decoded.segments[3].type == CellSegmentType::Probes);

    const CellSegment* terrain = decoded.Find(CellSegmentType::Terrain);
    const CellSegment* terrainExpected = pkg.Find(CellSegmentType::Terrain);
    WT_CHECK(t, terrain != nullptr && terrainExpected != nullptr);
    WT_CHECK(t, terrain != nullptr && terrain->payload.size() == 1024 * 1024);
    WT_CHECK(t, terrain != nullptr && terrainExpected != nullptr &&
                   terrain->payload == terrainExpected->payload);
    WT_CHECK(t, terrain != nullptr && terrain->payload[12345] ==
                   static_cast<u8>((12345u * 31u + 7u) & 0xFFu));

    const CellSegment* entities = decoded.Find(CellSegmentType::Entities);
    WT_CHECK(t, entities != nullptr && entities->payload.size() == 27);
    const CellSegment* probes = decoded.Find(CellSegmentType::Probes);
    WT_CHECK(t, probes != nullptr && probes->payload.empty());
    WT_CHECK(t, decoded.Find(CellSegmentType::Lightmap) != nullptr);
    WT_CHECK(t, decoded.Encode() == bytes);

    // 零段包（仅头）。
    CellPackage empty;
    empty.coord = CellCoord{0, 0};
    empty.boundsMin = CellMinXZ(empty.coord);
    empty.boundsMax = CellMaxXZ(empty.coord);
    const std::vector<u8> emptyBytes = empty.Encode();
    WT_CHECK(t, emptyBytes.size() == kHeaderSize);
    CellPackage emptyDecoded;
    WT_CHECK(t, CellPackage::Decode(emptyBytes, emptyDecoded));
    WT_CHECK(t, emptyDecoded.segments.empty() && emptyDecoded.coord == CellCoord{0, 0});
    WT_CHECK(t, emptyDecoded.Encode() == emptyBytes);

    // SetSegment 覆盖 + Find 可变重载。
    CellPackage replace;
    replace.SetSegment(CellSegmentType::Entities, std::vector<u8>{1, 2, 3});
    replace.SetSegment(CellSegmentType::Entities, std::vector<u8>{9});
    WT_CHECK(t, replace.segments.size() == 1);
    WT_CHECK(t, replace.Find(CellSegmentType::Entities) != nullptr &&
                   replace.Find(CellSegmentType::Entities)->payload == std::vector<u8>{9});
    CellPackage& mutableRef = replace;
    if (CellSegment* seg = mutableRef.Find(CellSegmentType::Entities); seg != nullptr) {
        seg->payload.push_back(8);
    }
    WT_CHECK(t, replace.Find(CellSegmentType::Entities)->payload.size() == 2);

    // ---- 坏包拒载（不崩、error 非空、out 保持原样）----
    CellPackage basePkg;
    basePkg.coord = CellCoord{2, -3};
    basePkg.boundsMin = CellMinXZ(basePkg.coord); // (32, -48)
    basePkg.boundsMax = CellMaxXZ(basePkg.coord); // (48, -32)
    basePkg.SetSegment(CellSegmentType::Terrain, std::vector<u8>{1, 2, 3, 4, 5, 6, 7, 8});
    basePkg.SetSegment(CellSegmentType::Entities, std::vector<u8>{0x7B, 0x7D});
    const std::vector<u8> base = basePkg.Encode();

    CellPackage sentinel;
    sentinel.coord = CellCoord{9, 9};
    sentinel.boundsMin = CellMinXZ(sentinel.coord);
    sentinel.boundsMax = CellMaxXZ(sentinel.coord);
    sentinel.SetSegment(CellSegmentType::Entities, std::vector<u8>{7});

    const auto expectBad = [&t, &sentinel](const std::vector<u8>& bad, const char* what) {
        (void)what;
        std::string badError = "sentinel";
        CellPackage out = sentinel;
        const bool ok = CellPackage::Decode(bad, out, &badError);
        const CellSegment* seg = out.Find(CellSegmentType::Entities);
        WT_CHECK(t, !ok);
        WT_CHECK(t, !badError.empty());
        WT_CHECK(t, out.coord == CellCoord{9, 9} && out.segments.size() == 1 &&
                       seg != nullptr && seg->payload == std::vector<u8>{7});
    };

    expectBad({}, "empty");
    {
        std::vector<u8> b = base;
        b.resize(10);
        expectBad(b, "short header");
    }
    {
        std::vector<u8> b = base;
        b[0] = 'X';
        expectBad(b, "bad magic");
    }
    {
        std::vector<u8> b = base;
        PatchU16(b, 4, 2);
        expectBad(b, "bad version");
    }
    {
        std::vector<u8> b = base;
        b[6] = 1;
        expectBad(b, "compress != 0");
    }
    {
        std::vector<u8> b = base;
        b[7] = 1;
        expectBad(b, "header reserved != 0");
    }
    {
        std::vector<u8> b = base;
        PatchU32(b, 32, 0xFFFFFFFFu);
        expectBad(b, "huge segment count");
    }
    {
        std::vector<u8> b = base;
        b.resize(kHeaderSize + kEntrySize); // 声明 2 段但只剩 1 项段表
        expectBad(b, "truncated table");
    }
    {
        std::vector<u8> b = base;
        PatchU32(b, kHeaderSize + 4, static_cast<u32>(base.size() + 4));
        expectBad(b, "offset out of range");
    }
    {
        std::vector<u8> b = base;
        PatchU32(b, kHeaderSize + 8, 0xFFFFFFF0u);
        expectBad(b, "size out of range");
    }
    {
        std::vector<u8> b = base;
        const u32 firstOffset = ReadU32At(base, kHeaderSize + 4);
        PatchU32(b, kHeaderSize + kEntrySize + 4, firstOffset);
        expectBad(b, "overlapping payloads");
    }
    {
        std::vector<u8> b = base;
        PatchU16(b, kHeaderSize + kEntrySize, 1); // 第二段改成 Entities，与第一段重复
        expectBad(b, "duplicate type");
    }
    {
        std::vector<u8> b = base;
        PatchU16(b, kHeaderSize, 99);
        expectBad(b, "unknown type");
    }
    {
        std::vector<u8> b = base;
        PatchU16(b, kHeaderSize + 2, 1);
        expectBad(b, "segment flags != 0");
    }
    {
        std::vector<u8> b = base;
        PatchU32(b, kHeaderSize + 12, 1);
        expectBad(b, "segment reserved != 0");
    }
    {
        std::vector<u8> b = base;
        PatchU32(b, 16, 0x7FC00000u); // NaN
        expectBad(b, "NaN bbox");
    }
    {
        std::vector<u8> b = base;
        PatchU32(b, 24, 0); // maxX = 0 < minX = 32
        expectBad(b, "bbox min > max");
    }
    {
        std::vector<u8> b = base;
        b.pop_back();
        expectBad(b, "truncated payload");
    }

    // 任意前缀截断全部拒载（不崩、不越界读）。
    {
        const LogLevel savedLevel = Log::GetLevel();
        Log::SetLevel(LogLevel::Off);
        bool allPrefixesRejected = true;
        for (usize cut = 0; cut < base.size(); ++cut) {
            std::vector<u8> prefix(base.begin(), base.begin() + static_cast<std::ptrdiff_t>(cut));
            CellPackage tmp;
            if (CellPackage::Decode(prefix, tmp)) {
                allPrefixesRejected = false;
                break;
            }
        }
        CellPackage full;
        const bool fullOk = CellPackage::Decode(base, full);
        Log::SetLevel(savedLevel);
        WT_CHECK(t, allPrefixesRejected);
        WT_CHECK(t, fullOk && full.coord == CellCoord{2, -3} && full.segments.size() == 2);
    }

    // 编码期校验：重复段/未知段 → 空 vector + ERROR（不产出不可解码的包）。
    {
        CellPackage dup;
        dup.segments.push_back(CellSegment{CellSegmentType::Entities, {1}});
        dup.segments.push_back(CellSegment{CellSegmentType::Entities, {2}});
        WT_CHECK(t, dup.Encode().empty());
        CellPackage unknown;
        unknown.segments.push_back(CellSegment{static_cast<CellSegmentType>(99), {1}});
        WT_CHECK(t, unknown.Encode().empty());
    }
}

// ---- ENTITIES 片段（10 实体样本：_uid / parent / 引用字段）-------------------

struct SampleScene {
    Scene scene{"world_selftest_sample"};
    std::vector<EntityId> ids;
    std::vector<Entity*> entities; // 创建序（与 order 一致）
};

void MakeSampleScene(SampleScene& out) {
    Scene& scene = out.scene;

    Entity& camera = scene.CreateEntity("Camera", "camera");
    camera.transform.SetLocalPosition(glm::vec3{1.5f, 2.5f, -3.5f});
    camera.transform.SetLocalEuler(glm::vec3{0.1f, 0.2f, 0.3f});
    Camera& cameraComp = camera.Add<Camera>();
    cameraComp.fovY = 50.0f;
    cameraComp.nearPlane = 0.2f;
    cameraComp.farPlane = 250.0f;
    cameraComp.priority = 3;
    cameraComp.clearColor = glm::vec4{0.10f, 0.20f, 0.30f, 1.0f};

    Entity& player = scene.CreateEntity("Player", "player");
    player.transform.SetLocalPosition(glm::vec2{160.0f, 120.0f});
    SpriteRenderer& sprite = player.Add<SpriteRenderer>();
    sprite.texturePath = "textures/hero.png";
    sprite.textureRef.id = "guid:hero-tex";
    sprite.uv = Rect{0.0f, 0.0f, 0.25f, 0.5f};
    sprite.size = glm::vec2{64.0f, 64.0f};
    sprite.layer = 2;
    sprite.color = glm::vec4{1.0f, 0.9f, 0.8f, 1.0f};
    BoxCollider& collider = player.Add<BoxCollider>();
    collider.size = glm::vec2{32.0f, 48.0f};
    collider.offset = glm::vec2{0.0f, -4.0f};
    collider.isTrigger = true;
    player.Add<Animator>(); // 默认 clip 为空：序列化往返稳定

    Entity& hat = scene.CreateEntity("Player_Hat", "accessory");
    hat.transform.SetLocalPosition(glm::vec3{-0.5f, 0.75f, 0.0f});
    hat.transform.SetLocalRotation(0.5f);
    hat.transform.SetLocalScale(glm::vec2{0.5f, 0.5f});
    hat.transform.SetParent(&player.transform);
    hat.Add<SpriteRenderer>().texturePath = "textures/hat.png";
    hat.Add<Rotator>().degreesPerSecond = 45.0f;

    Entity& sun = scene.CreateEntity("Light_Sun", "light");
    sun.transform.SetLocalEuler(glm::vec3{0.8f, -0.6f, 0.0f});
    Light& sunLight = sun.Add<Light>();
    sunLight.type = Light::Type::Sun;
    sunLight.color = glm::vec3{1.0f, 0.95f, 0.85f};
    sunLight.intensity = 1.25f;
    sunLight.castShadow = true;
    sunLight.importantBias = 2;

    Entity& terrain = scene.CreateEntity("Terrain", "terrain");
    MeshRenderer& terrainMesh = terrain.Add<MeshRenderer>();
    terrainMesh.primitive = MeshRenderer::Primitive::Terrain;
    terrainMesh.texturePath = "textures/grass.png";
    terrainMesh.textureRef.id = "guid:grass";
    terrainMesh.textureRef.path = "textures/grass.png";

    Entity& crate = scene.CreateEntity("Crate_01", "prop");
    crate.transform.SetLocalPosition(glm::vec3{4.0f, 0.0f, -2.0f});
    MeshRenderer& crateMesh = crate.Add<MeshRenderer>();
    crateMesh.primitive = MeshRenderer::Primitive::Box;
    crateMesh.size = glm::vec3{1.0f, 1.0f, 1.0f};
    crateMesh.texturePath = "textures/crate.png";
    crateMesh.textureRef.id = "guid:crate";
    crateMesh.receiveLight = false;
    crateMesh.alphaTest = true;
    crateMesh.alphaCutoff = 0.35f;
    crateMesh.color = glm::vec4{0.8f, 0.7f, 0.6f, 1.0f};

    Entity& group = scene.CreateEntity("Empty_Group", "group");
    group.active = false;

    Entity& childA = scene.CreateEntity("Child_A", "prop");
    childA.transform.SetLocalPosition(glm::vec2{1.0f, 2.0f});
    childA.transform.SetParent(&group.transform);
    CameraTarget& target = childA.Add<CameraTarget>();
    target.offset = glm::vec2{0.0f, 8.0f};

    Entity& heroModel = scene.CreateEntity("Hero_Model", "prop");
    heroModel.transform.SetLocalEuler(glm::vec3{0.0f, 1.5707963f, 0.0f});
    MeshRenderer& heroMesh = heroModel.Add<MeshRenderer>();
    heroMesh.primitive = MeshRenderer::Primitive::Box;
    heroMesh.modelPath = "models/hero.glb";
    heroMesh.modelRef.id = "guid:hero-model";
    heroMesh.modelRef.path = "models/hero.glb";

    Entity& ambient = scene.CreateEntity("Ambient_Sky", "lighting");
    AmbientLight& ambientComp = ambient.Add<AmbientLight>();
    ambientComp.skyIntensity = 0.8f;
    ambientComp.fogMode = AmbientLight::FogMode::Exponential;
    ambientComp.fogColor = glm::vec3{0.5f, 0.55f, 0.6f};
    ambientComp.fogDensity = 0.004f;
    ambientComp.exposure = 1.2f;

    out.entities = {&camera, &player, &hat, &sun, &terrain,
                    &crate,  &group,  &childA, &heroModel, &ambient};
    for (Entity* entity : out.entities) {
        out.ids.push_back(entity->id);
    }
}

void RunEntityFragmentTests(TestContext& t) {
    SampleScene sample;
    MakeSampleScene(sample);
    Scene& scene = sample.scene;
    WT_CHECK(t, scene.EntityCount() == 10);
    const std::string originalText = SceneSerializer::SaveToString(scene);
    WT_CHECK(t, SceneSerializer::SaveToString(scene) == originalText);

    // 片段：10 实体、恒带 _uid、parent 为片段内序号、输入顺序无关。
    const std::string fragment = SceneSerializer::SaveEntityFragment(scene, sample.ids);
    std::vector<EntityId> reversed(sample.ids.rbegin(), sample.ids.rend());
    WT_CHECK(t, SceneSerializer::SaveEntityFragment(scene, reversed) == fragment);

    const Json fragJson = Json::parse(fragment, nullptr, false);
    WT_CHECK(t, !fragJson.is_discarded() && fragJson.is_object());
    WT_CHECK(t, fragJson.value("version", 0) == SceneSerializer::kVersion);
    WT_CHECK(t, fragJson.contains("entities") && fragJson["entities"].is_array() &&
                   fragJson["entities"].size() == 10);

    auto indexOfName = [&fragJson](const std::string& name) -> int {
        for (usize i = 0; i < fragJson["entities"].size(); ++i) {
            if (fragJson["entities"][i].value("name", std::string{}) == name) {
                return static_cast<int>(i);
            }
        }
        return -1;
    };

    bool uidOk = true;
    for (usize i = 0; i < sample.entities.size(); ++i) {
        const Json& item = fragJson["entities"][i];
        uidOk = uidOk && item.contains("_uid") && item["_uid"].is_number_integer() &&
                item["_uid"].get<u64>() == sample.entities[i]->uid &&
                item.value("name", std::string{}) == sample.entities[i]->name;
    }
    WT_CHECK(t, uidOk);

    const int playerIdx = indexOfName("Player");
    const int hatIdx = indexOfName("Player_Hat");
    const int groupIdx = indexOfName("Empty_Group");
    const int childIdx = indexOfName("Child_A");
    WT_CHECK(t, playerIdx >= 0 && hatIdx >= 0 && groupIdx >= 0 && childIdx >= 0);
    WT_CHECK(t, fragJson["entities"][static_cast<usize>(hatIdx)]["transform"]["parent"].get<int>() ==
                   playerIdx + 1);
    WT_CHECK(t, fragJson["entities"][static_cast<usize>(childIdx)]["transform"]["parent"].get<int>() ==
                   groupIdx + 1);
    WT_CHECK(t, fragJson["entities"][0]["transform"]["parent"].get<int>() == 0); // Camera 顶层

    // 打包进 GSCP：ENTITIES 段 → 解码 → 取出文本。
    CellPackage pkg;
    pkg.coord = CellCoord{0, 0};
    pkg.boundsMin = CellMinXZ(pkg.coord);
    pkg.boundsMax = CellMaxXZ(pkg.coord);
    pkg.SetSegment(CellSegmentType::Entities,
                   std::vector<u8>(fragment.begin(), fragment.end()));
    const std::vector<u8> packageBytes = pkg.Encode();
    CellPackage decodedPkg;
    WT_CHECK(t, CellPackage::Decode(packageBytes, decodedPkg));
    const CellSegment* entitiesSeg = decodedPkg.Find(CellSegmentType::Entities);
    WT_CHECK(t, entitiesSeg != nullptr);
    const std::string payloadText =
        entitiesSeg != nullptr ? std::string(entitiesSeg->payload.begin(), entitiesSeg->payload.end())
                               : std::string{};

    // 解包 → 重挂进新场景 → SaveToString 与原场景逐字节一致（语义等价）+ uid 保留。
    Scene restored;
    usize loaded = 0;
    std::string error = "sentinel";
    WT_CHECK(t, SceneSerializer::LoadEntityFragment(restored, payloadText, &loaded, &error));
    WT_CHECK(t, loaded == 10 && error.empty());
    WT_CHECK(t, restored.EntityCount() == 10);
    WT_CHECK(t, SceneSerializer::SaveToString(restored) == originalText);

    bool restoredUidOk = true;
    for (const Entity* entity : sample.entities) {
        const Entity* match = restored.FindByName(entity->name);
        restoredUidOk = restoredUidOk && match != nullptr && match->uid == entity->uid &&
                        match->tag == entity->tag && match->active == entity->active;
    }
    WT_CHECK(t, restoredUidOk);

    Entity* rPlayer = restored.FindByName("Player");
    Entity* rHat = restored.FindByName("Player_Hat");
    Entity* rGroup = restored.FindByName("Empty_Group");
    Entity* rChild = restored.FindByName("Child_A");
    WT_CHECK(t, rPlayer != nullptr && rHat != nullptr &&
                   rHat->transform.GetParent() == &rPlayer->transform);
    WT_CHECK(t, rGroup != nullptr && rChild != nullptr &&
                   rChild->transform.GetParent() == &rGroup->transform);
    WT_CHECK(t, rHat != nullptr && rHat->Get<Rotator>() != nullptr &&
                   rHat->Get<Rotator>()->degreesPerSecond == 45.0f);
    // 引用字段（资产 id/路径）往返。
    Entity* rCrate = restored.FindByName("Crate_01");
    WT_CHECK(t, rCrate != nullptr && rCrate->Get<MeshRenderer>() != nullptr &&
                   rCrate->Get<MeshRenderer>()->textureRef.id == "guid:crate" &&
                   rCrate->Get<MeshRenderer>()->alphaTest &&
                   rCrate->Get<MeshRenderer>()->alphaCutoff == 0.35f &&
                   !rCrate->Get<MeshRenderer>()->receiveLight);
    Entity* rHero = restored.FindByName("Hero_Model");
    WT_CHECK(t, rHero != nullptr && rHero->Get<MeshRenderer>() != nullptr &&
                   rHero->Get<MeshRenderer>()->modelPath == "models/hero.glb" &&
                   rHero->Get<MeshRenderer>()->modelRef.id == "guid:hero-model");
    Entity* rPlayerSprite = restored.FindByName("Player");
    WT_CHECK(t, rPlayerSprite != nullptr && rPlayerSprite->Get<SpriteRenderer>() != nullptr &&
                   rPlayerSprite->Get<SpriteRenderer>()->textureRef.id == "guid:hero-tex");

    // 追加模式：片段加载不破坏已有实体；uid 冲突告警并改用新 uid。
    {
        Scene target;
        Entity& existing = target.CreateEntity("Existing", "base");
        existing.uid = 5;
        target.ReserveUid(5);

        Scene other;
        Entity& unique = other.CreateEntity("Unique", "base");
        unique.uid = 42;
        other.ReserveUid(42);
        const std::string uniqueFrag = SceneSerializer::SaveEntityFragment(other, {unique.id});
        usize uniqueLoaded = 0;
        WT_CHECK(t, SceneSerializer::LoadEntityFragment(target, uniqueFrag, &uniqueLoaded));
        WT_CHECK(t, uniqueLoaded == 1 && target.EntityCount() == 2);
        const Entity* restoredUnique = target.FindByName("Unique");
        WT_CHECK(t, restoredUnique != nullptr && restoredUnique->uid == 42);
        WT_CHECK(t, existing.uid == 5);
    }
    {
        Scene target;
        target.CreateEntity("Existing");
        Scene other;
        Entity& sameUid = other.CreateEntity("Collide");
        sameUid.uid = 1; // 与 target 的自动 uid（1）相同
        other.ReserveUid(1);
        const std::string collideFrag = SceneSerializer::SaveEntityFragment(other, {sameUid.id});
        usize collideLoaded = 0;
        WT_CHECK(t, SceneSerializer::LoadEntityFragment(target, collideFrag, &collideLoaded));
        WT_CHECK(t, collideLoaded == 1 && target.EntityCount() == 2);
        const Entity* restoredCollide = target.FindByName("Collide");
        WT_CHECK(t, restoredCollide != nullptr && restoredCollide->uid != 1);
    }

    // 子集片段：父不在片段内 → parent 写 0，加载后为顶层（不报错）。
    {
        Scene chain;
        Entity& root = chain.CreateEntity("RootA");
        Entity& child = chain.CreateEntity("ChildB");
        child.transform.SetParent(&root.transform);
        const std::string subset = SceneSerializer::SaveEntityFragment(chain, {child.id});
        const Json subsetJson = Json::parse(subset, nullptr, false);
        WT_CHECK(t, !subsetJson.is_discarded() && subsetJson["entities"].size() == 1 &&
                       subsetJson["entities"][0]["transform"]["parent"].get<int>() == 0);
        Scene fresh;
        usize subsetLoaded = 0;
        WT_CHECK(t, SceneSerializer::LoadEntityFragment(fresh, subset, &subsetLoaded));
        WT_CHECK(t, subsetLoaded == 1 && fresh.EntityCount() == 1);
        const Entity* freshChild = fresh.FindByName("ChildB");
        WT_CHECK(t, freshChild != nullptr && freshChild->transform.GetParent() == nullptr);
    }

    // 空片段：合法，加载 0 个。
    {
        const std::string emptyFrag = SceneSerializer::SaveEntityFragment(scene, {});
        const Json emptyJson = Json::parse(emptyFrag, nullptr, false);
        WT_CHECK(t, !emptyJson.is_discarded() && emptyJson["entities"].is_array() &&
                       emptyJson["entities"].empty());
        Scene fresh;
        usize emptyLoaded = 99;
        WT_CHECK(t, SceneSerializer::LoadEntityFragment(fresh, emptyFrag, &emptyLoaded));
        WT_CHECK(t, emptyLoaded == 0 && fresh.EntityCount() == 0);
    }

    // 坏片段：拒载 + error + 场景保持原样。
    {
        const char* badFrags[] = {
            "{ bad json",
            "[]",
            R"({"version":9,"entities":[]})",
            R"({"version":2})",
            R"({"version":2,"entities":{}})",
        };
        bool badAllRejected = true;
        for (const char* bad : badFrags) {
            Scene keep;
            keep.CreateEntity("Keep", "keep");
            const std::string before = SceneSerializer::SaveToString(keep);
            usize badLoaded = 77;
            std::string badError = "sentinel";
            const bool ok = SceneSerializer::LoadEntityFragment(keep, bad, &badLoaded, &badError);
            badAllRejected = badAllRejected && !ok && !badError.empty() &&
                             keep.EntityCount() == 1 &&
                             SceneSerializer::SaveToString(keep) == before;
        }
        WT_CHECK(t, badAllRejected);
    }

    // 既有整场序列化语义不变：SaveToString → LoadFromString → SaveToString 逐字节一致。
    {
        Scene reload;
        std::string reloadError;
        WT_CHECK(t, SceneSerializer::LoadFromString(reload, originalText, &reloadError));
        WT_CHECK(t, reloadError.empty());
        WT_CHECK(t, SceneSerializer::SaveToString(reload) == originalText);
    }
}

} // namespace

int RunWorldSelfTest() {
    const LogLevel savedLevel = Log::GetLevel();
    g_SinkErrors = 0;
    g_SinkWarns = 0;
    Log::AddSink(&SelfTestSink, nullptr);
    // 数据层自测故意注入大量坏数据：主体段关闭终端日志输出，末尾单独验证 ERROR 日志策略。
    Log::SetLevel(LogLevel::Off);

    TestContext t;
    RunLayoutTests(t);
    RunWorldIndexTests(t);
    RunCellPackageTests(t);
    RunEntityFragmentTests(t);

    Log::SetLevel(savedLevel == LogLevel::Off ? LogLevel::Info : savedLevel);
    std::printf(
        "[WorldSelfTest] 以下 2 行 ERROR 为故意注入坏数据的预期日志（验证拒载路径会报 ERROR）：\n");
    {
        const int before = g_SinkErrors;
        WorldIndex index;
        std::string error;
        const bool ok = WorldIndex::Parse("{ broken", index, &error);
        t.Check(!ok && !error.empty() && g_SinkErrors == before + 1,
                "WorldIndex 坏 JSON 报 ERROR 且拒载", __LINE__);
    }
    {
        const int before = g_SinkErrors;
        CellPackage pkg;
        std::string error;
        const std::vector<u8> junk{1, 2, 3};
        const bool ok = CellPackage::Decode(junk, pkg, &error);
        t.Check(!ok && !error.empty() && g_SinkErrors == before + 1,
                "CellPackage 坏包报 ERROR 且拒载", __LINE__);
    }

    Log::RemoveSink(&SelfTestSink, nullptr);
    Log::SetLevel(savedLevel);
    std::printf(
        "[WorldSelfTest] WorldLayout/WorldIndex/CellPackage/ENTITIES checks=%d failures=%d\n",
        t.checks, t.failures);
    std::printf("[WorldSelfTest] %s\n", t.failures == 0 ? "PASS" : "FAIL");
    return t.failures;
}

} // namespace gs::editor

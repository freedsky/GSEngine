#include "editor/core/TerrainEdit.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "core/Log.h"
#include "editor/core/UndoStack.h"
#include "framework/Terrain/TerrainDataAsset.h"
#include "framework/Terrain/TerrainSystem.h"
#include "framework/World/WorldHost.h"

namespace gs::editor {
namespace {

constexpr float kPreviewInvalidateInterval = 0.05f;
constexpr float kMaxFrameDt = 0.1f;

bool SameFloatBits(float a, float b) noexcept {
    return std::bit_cast<u32>(a) == std::bit_cast<u32>(b);
}

TerrainEditConfig SanitizeConfig(TerrainEditConfig config) noexcept {
    if (config.brush != BrushType::Raise && config.brush != BrushType::Lower &&
        config.brush != BrushType::Smooth && config.brush != BrushType::Flatten &&
        config.brush != BrushType::PaintLayer) {
        config.brush = BrushType::Raise;
    }
    config.layerIndex = std::clamp(config.layerIndex, 0, 3);
    if (!std::isfinite(config.radius)) {
        config.radius = 4.0f;
    }
    config.radius = std::clamp(config.radius, kTerrainBrushMinRadius, kTerrainBrushMaxRadius);
    if (!std::isfinite(config.strength)) {
        config.strength = 4.0f;
    }
    config.strength = std::clamp(config.strength, kTerrainBrushMinStrength, kTerrainBrushMaxStrength);
    if (!std::isfinite(config.flattenHeight)) {
        config.flattenHeight = 0.0f;
    }
    return config;
}

int FloorDiv(int value, int divisor) noexcept {
    int q = value / divisor;
    const int r = value % divisor;
    if (r < 0) {
        --q;
    }
    return q;
}

u64 GridVertexKey(int gx, int gy) noexcept {
    return (static_cast<u64>(static_cast<u32>(gx)) << 32u) | static_cast<u64>(static_cast<u32>(gy));
}

// M17.4：4 层权重归一化量化（非负、层 >= layerCount 归零、4 层之和恰为 255）。
// 最大余数法保证确定性且同输入逐位同输出；若输入全 0 则回落 layer0=255。
std::array<u8, 4> QuantizeLayerWeights(const std::array<float, 4>& input, int layerCount) {
    std::array<double, 4> values{};
    double sum = 0.0;
    for (int i = 0; i < 4; ++i) {
        if (i < layerCount && std::isfinite(input[static_cast<std::size_t>(i)]) &&
            input[static_cast<std::size_t>(i)] > 0.0f) {
            values[static_cast<std::size_t>(i)] = static_cast<double>(input[static_cast<std::size_t>(i)]);
            sum += values[static_cast<std::size_t>(i)];
        }
    }
    if (!(sum > 0.0)) {
        return std::array<u8, 4>{255, 0, 0, 0};
    }
    std::array<int, 4> quantized{};
    std::array<double, 4> fractions{};
    int used = 0;
    for (int i = 0; i < 4; ++i) {
        if (i < layerCount) {
            const double scaled = values[static_cast<std::size_t>(i)] / sum * 255.0;
            quantized[static_cast<std::size_t>(i)] = static_cast<int>(std::floor(scaled));
            fractions[static_cast<std::size_t>(i)] = scaled - static_cast<double>(quantized[static_cast<std::size_t>(i)]);
            used += quantized[static_cast<std::size_t>(i)];
        }
    }
    int remainder = 255 - used;
    while (remainder > 0) {
        int best = 0;
        double bestFraction = -1.0;
        for (int i = 0; i < layerCount; ++i) {
            if (fractions[static_cast<std::size_t>(i)] > bestFraction) {
                bestFraction = fractions[static_cast<std::size_t>(i)];
                best = i;
            }
        }
        ++quantized[static_cast<std::size_t>(best)];
        fractions[static_cast<std::size_t>(best)] = -1.0;
        --remainder;
    }
    std::array<u8, 4> out{};
    for (int i = 0; i < 4; ++i) {
        out[static_cast<std::size_t>(i)] = static_cast<u8>(quantized[static_cast<std::size_t>(i)]);
    }
    return out;
}

bool RaySlab(float origin, float dir, float minV, float maxV, float& tMin, float& tMax) noexcept {
    if (std::abs(dir) < 1.0e-8f) {
        return origin >= minV && origin <= maxV;
    }
    const float inv = 1.0f / dir;
    float t1 = (minV - origin) * inv;
    float t2 = (maxV - origin) * inv;
    if (t1 > t2) {
        std::swap(t1, t2);
    }
    tMin = std::max(tMin, t1);
    tMax = std::min(tMax, t2);
    return tMin <= tMax;
}

bool RayTriangle(const glm::vec3& origin, const glm::vec3& dir, const glm::vec3& a,
                 const glm::vec3& b, const glm::vec3& c, float& outT) noexcept {
    const glm::vec3 edge1 = b - a;
    const glm::vec3 edge2 = c - a;
    const glm::vec3 p = glm::cross(dir, edge2);
    const float det = glm::dot(edge1, p);
    if (std::abs(det) < 1.0e-9f) {
        return false;
    }
    const float inv = 1.0f / det;
    const glm::vec3 tv = origin - a;
    const float u = glm::dot(tv, p) * inv;
    if (u < -1.0e-5f || u > 1.0f + 1.0e-5f) {
        return false;
    }
    const glm::vec3 q = glm::cross(tv, edge1);
    const float v = glm::dot(dir, q) * inv;
    if (v < -1.0e-5f || u + v > 1.0f + 1.0e-5f) {
        return false;
    }
    const float t = glm::dot(edge2, q) * inv;
    if (t < 0.0f) {
        return false;
    }
    outT = t;
    return true;
}

std::string MissingReason(const std::vector<CellCoord>& missing) {
    if (missing.empty()) {
        return {};
    }
    const CellCoord& first = missing.front();
    if (missing.size() == 1u) {
        return std::format("覆盖不足：cell ({}, {}) 未驻留", first.x, first.y);
    }
    return std::format("覆盖不足：cell ({}, {}) 等 {} 块未驻留", first.x, first.y, missing.size());
}

class TerrainBrushCommand final : public Command {
public:
    struct TileChange {
        CellCoord coord{};
        std::array<float, kTerrainTileHeightCount> before{};
        std::array<float, kTerrainTileHeightCount> after{};
        std::array<u8, kTerrainTileWeightCount> beforeWeights{};
        std::array<u8, kTerrainTileWeightCount> afterWeights{};
        u8 beforeLayerCount = 0;
        u8 afterLayerCount = 0;
        std::array<TerrainLayer, 4> beforeLayers{};
        std::array<TerrainLayer, 4> afterLayers{};
    };

    TerrainBrushCommand(WorldHost* host, TerrainSystem* terrain, std::vector<TileChange> changes,
                        std::string name, EntityId terrainEntity = {})
        : host_(host), terrain_(terrain), changes_(std::move(changes)), name_(std::move(name)),
          terrainEntity_(terrainEntity) {
        // 记录地形实体 uid：场景结构撤销/整场重载后实体 id 会重排，按 uid 解析回目标地形。
        if (terrain_ != nullptr && !terrainEntity.IsNull()) {
            terrainEntityUid_ = terrain_->TerrainEntityUid(terrainEntity);
        }
    }

    void Undo() override { Apply(true); }
    void Redo() override { Apply(false); }
    [[nodiscard]] const char* Name() const override { return name_.c_str(); }

private:
    void Apply(bool undo) {
        if (host_ == nullptr && terrain_ != nullptr) {
            // 结构重载后按 uid 解析回地形实体；解析不到时退回记录 id / 活动地形。
            EntityId entity = terrainEntity_;
            if (terrainEntityUid_ != 0) {
                if (const EntityId byUid = terrain_->TerrainEntityByUid(terrainEntityUid_);
                    !byUid.IsNull()) {
                    entity = byUid;
                }
            }
            if (entity.IsNull()) {
                entity = terrain_->ActiveTerrainEntity();
            }
            // AssetOf 懒补建绑定（不依赖本帧 UpdateComponent 是否已扫描）；资产 Tile 懒读文件，
            // 因此 tile 未被驻留缓存也能恢复。
            TerrainDataAsset* asset = entity.IsNull() ? nullptr : terrain_->AssetOf(entity);
            if (asset == nullptr) {
                GS_LOG_WARN("地形编辑: {}时未找到地形资产（实体 {}），跳过 {} 个 tile 的恢复",
                            undo ? "撤销" : "重做", entity.IsNull() ? "空" : std::to_string(entity.index),
                            changes_.size());
                return;
            }
            for (const TileChange& change : changes_) {
                const TerrainTileData* current = asset->IsInRange(change.coord)
                                                     ? asset->Tile(change.coord)
                                                     : nullptr;
                if (current == nullptr) {
                    GS_LOG_WARN("地形编辑: {}时 cell ({},{}) 数据不可读，跳过该 tile 的恢复",
                                undo ? "撤销" : "重做", change.coord.x, change.coord.y);
                    continue;
                }
                TerrainTileData tile = *current;
                tile.heights = undo ? change.before : change.after;
                tile.weights = undo ? change.beforeWeights : change.afterWeights;
                tile.layerCount = undo ? change.beforeLayerCount : change.afterLayerCount;
                tile.layers = undo ? change.beforeLayers : change.afterLayers;
                if (!terrain_->WriteTile(entity, change.coord, tile, true)) {
                    GS_LOG_WARN("地形编辑: {}时 cell ({},{}) 写入失败", undo ? "撤销" : "重做",
                                change.coord.x, change.coord.y);
                }
            }
            return;
        }
        if (host_ == nullptr) {
            return;
        }
        for (const TileChange& change : changes_) {
            const TerrainTileData* current = host_->TerrainOf(change.coord);
            if (current == nullptr) {
                GS_LOG_WARN("地形编辑: {}时 cell ({},{}) 未驻留，跳过该 tile 的恢复",
                            undo ? "撤销" : "重做", change.coord.x, change.coord.y);
                continue;
            }
            TerrainTileData tile = *current;
            tile.heights = undo ? change.before : change.after;
            tile.weights = undo ? change.beforeWeights : change.afterWeights;
            tile.layerCount = undo ? change.beforeLayerCount : change.afterLayerCount;
            tile.layers = undo ? change.beforeLayers : change.afterLayers;
            (void)host_->SetTerrainTileData(change.coord, std::move(tile), true);
            if (terrain_ != nullptr) {
                terrain_->Invalidate(change.coord);
            }
        }
    }

    WorldHost* host_ = nullptr;
    TerrainSystem* terrain_ = nullptr;
    EntityId terrainEntity_{};
    u64 terrainEntityUid_ = 0;
    std::vector<TileChange> changes_;
    std::string name_;
};

} // namespace

struct TerrainEdit::Impl {
    struct StrokeCell {
        CellCoord coord{};
        std::array<float, kTerrainTileHeightCount> before{};
        std::array<u8, kTerrainTileWeightCount> beforeWeights{};
        std::array<TerrainLayer, 4> beforeLayers{};
        u8 beforeLayerCount = 0;
    };

    TerrainEditConfig config;
    bool enabled = false;
    bool available = false;
    std::string reason;
    TerrainRayHit hover;
    std::vector<CellCoord> coverage;
    std::vector<CellCoord> missing;

    bool stroking = false;
    BrushType strokeBrush = BrushType::Raise;
    float strokeRadius = 0.0f;
    float strokeStrength = 0.0f;
    float flattenTarget = 0.0f;
    int strokeLayer = 0;
    std::vector<StrokeCell> strokeCells;
    std::vector<CellCoord> strokePins;
    float previewTimer = 0.0f;
    bool previewInvalidated = false;

    // R2：当前笔刷上下文（curHost 非空 = 旧 WorldHost 通道；否则走 TerrainSystem 指定地形实体）
    WorldHost* curHost = nullptr;
    TerrainSystem* curSystem = nullptr;
    EntityId curTerrainEntity{};     // 选区/活动地形（未显式指定实体时的回退）
    EntityId strokeTerrainEntity{};  // 进行中 stroke 的目标地形实体（从按下到提交/取消不变）

    [[nodiscard]] EntityId TargetOf(const TerrainRayHit& hit) const noexcept {
        return hit.terrainEntity.IsNull() ? curTerrainEntity : hit.terrainEntity;
    }

    [[nodiscard]] const TerrainTileData* TileOf(EntityId terrain, const CellCoord& coord) const {
        if (curHost != nullptr) {
            return curHost->TerrainOf(coord);
        }
        return curSystem != nullptr ? curSystem->TileFor(terrain, coord) : nullptr;
    }
    bool SetTileData(EntityId terrain, const CellCoord& coord, TerrainTileData tile,
                     bool markDirty) {
        if (curHost != nullptr) {
            return curHost->SetTerrainTileData(coord, std::move(tile), markDirty);
        }
        if (curSystem == nullptr) {
            return false;
        }
        TerrainTileData* dst = curSystem->EditTileFor(terrain, coord);
        if (dst == nullptr) {
            return false;
        }
        *dst = std::move(tile);
        if (markDirty) {
            curSystem->MarkTileDirtyFor(terrain, coord);
        }
        return true;
    }
    void SetPins(const std::vector<CellCoord>& pins) {
        if (curHost != nullptr) {
            curHost->SetTerrainStrokePins(pins);
        } else if (curSystem != nullptr) {
            curSystem->SetStrokePins(pins);
        }
    }
    void MarkDirty(EntityId terrain, const CellCoord& coord) {
        if (curHost != nullptr) {
            curHost->MarkTerrainDirty(coord);
        } else if (curSystem != nullptr) {
            curSystem->MarkTileDirtyFor(terrain, coord);
        }
    }
    void Invalidate(EntityId terrain, const CellCoord& coord) {
        if (curSystem == nullptr) {
            return;
        }
        if (curHost != nullptr) {
            curSystem->Invalidate(coord);
            return;
        }
        const Terrain* component = curSystem->TerrainFor(terrain);
        if (component != nullptr) {
            curSystem->Invalidate(OffsetCell(coord, component->gridOffset));
        }
    }
    bool Raycast(const glm::vec3& origin, const glm::vec3& dir, TerrainRayHit& out) const {
        if (curHost != nullptr) {
            return TerrainEdit::RaycastTerrain(*curHost, origin, dir, out);
        }
        out = TerrainRayHit{};
        if (curSystem == nullptr) {
            return false;
        }
        gs::TerrainRayHit raw;
        if (!curSystem->Raycast(origin, dir, raw)) {
            return false;
        }
        out.hit = raw.hit;
        out.point = raw.point;
        out.cell = raw.cell;
        out.height = raw.height;
        out.terrainEntity = raw.terrainEntity;
        out.worldCell = raw.worldCell;
        return true;
    }
    void Gather(EntityId terrain, float cx, float cz, float radius,
                std::vector<CellCoord>& outCells, std::vector<CellCoord>& outMissing) const {
        if (curHost != nullptr) {
            TerrainEdit::GatherBrushCells(*curHost, cx, cz, radius, outCells, outMissing);
            return;
        }
        if (curSystem == nullptr || terrain.IsNull()) {
            outCells.clear();
            outMissing.clear();
            return;
        }
        curSystem->GatherBrushCellsFor(terrain, cx, cz, radius, outCells, outMissing);
    }

    [[nodiscard]] StrokeCell* FindStrokeCell(const CellCoord& coord) noexcept {
        for (StrokeCell& sc : strokeCells) {
            if (sc.coord == coord) {
                return &sc;
            }
        }
        return nullptr;
    }

    void ClearStrokeRuntime() noexcept {
        stroking = false;
        strokeCells.clear();
        strokePins.clear();
        strokeTerrainEntity = EntityId{};
        previewTimer = 0.0f;
        previewInvalidated = false;
    }
};

TerrainEdit::TerrainEdit() : m_Impl(std::make_unique<Impl>()) {}
TerrainEdit::~TerrainEdit() = default;

bool TerrainEdit::RaycastTerrain(const WorldHost& host, const glm::vec3& origin,
                                 const glm::vec3& dir, TerrainRayHit& out) {
    out = TerrainRayHit{};
    if (!std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z) ||
        !std::isfinite(dir.x) || !std::isfinite(dir.y) || !std::isfinite(dir.z)) {
        return false;
    }
    if (!(glm::dot(dir, dir) > 1.0e-12f)) {
        return false;
    }
    const std::vector<CellCoord> cells = host.TerrainCells();
    if (cells.empty()) {
        return false;
    }
    float bestT = std::numeric_limits<float>::infinity();
    CellCoord bestCell{};
    bool found = false;
    for (const CellCoord& coord : cells) {
        const TerrainTileData* tile = host.TerrainOf(coord);
        if (tile == nullptr) {
            continue;
        }
        const glm::vec3 tileOrigin = CellOrigin(coord);
        const float minX = tileOrigin.x - 1.0e-3f;
        const float maxX = tileOrigin.x + kWorldCellSize + 1.0e-3f;
        const float minZ = tileOrigin.z - 1.0e-3f;
        const float maxZ = tileOrigin.z + kWorldCellSize + 1.0e-3f;
        float minY = tile->heights[0];
        float maxY = minY;
        for (const float h : tile->heights) {
            minY = std::min(minY, h);
            maxY = std::max(maxY, h);
        }
        minY -= 1.0e-3f;
        maxY += 1.0e-3f;
        float tMin = 0.0f;
        float tMax = std::numeric_limits<float>::infinity();
        if (!RaySlab(origin.x, dir.x, minX, maxX, tMin, tMax) ||
            !RaySlab(origin.y, dir.y, minY, maxY, tMin, tMax) ||
            !RaySlab(origin.z, dir.z, minZ, maxZ, tMin, tMax)) {
            continue;
        }
        for (int row = 0; row < kTerrainCellQuads; ++row) {
            for (int col = 0; col < kTerrainCellQuads; ++col) {
                const std::size_t i00 =
                    static_cast<std::size_t>(row) * kTerrainTileGrid + static_cast<std::size_t>(col);
                const std::size_t i10 = i00 + 1u;
                const std::size_t i01 = i00 + kTerrainTileGrid;
                const std::size_t i11 = i01 + 1u;
                const float x0 = tileOrigin.x + static_cast<float>(col) * kTerrainVertexPitch;
                const float x1 = tileOrigin.x + static_cast<float>(col + 1) * kTerrainVertexPitch;
                const float z0 = tileOrigin.z + static_cast<float>(row) * kTerrainVertexPitch;
                const float z1 = tileOrigin.z + static_cast<float>(row + 1) * kTerrainVertexPitch;
                const glm::vec3 topLeft{x0, tile->heights[i00], z0};
                const glm::vec3 topRight{x1, tile->heights[i10], z0};
                const glm::vec3 bottomLeft{x0, tile->heights[i01], z1};
                const glm::vec3 bottomRight{x1, tile->heights[i11], z1};
                float t = 0.0f;
                if (RayTriangle(origin, dir, topLeft, bottomLeft, topRight, t) && t < bestT) {
                    bestT = t;
                    bestCell = coord;
                    found = true;
                }
                if (RayTriangle(origin, dir, topRight, bottomLeft, bottomRight, t) && t < bestT) {
                    bestT = t;
                    bestCell = coord;
                    found = true;
                }
            }
        }
    }
    if (!found) {
        return false;
    }
    out.hit = true;
    out.point = origin + dir * bestT;
    out.cell = bestCell;
    out.height = out.point.y;
    return true;
}

void TerrainEdit::GatherBrushCells(const WorldHost& host, float centerX, float centerZ,
                                   float radius, std::vector<CellCoord>& outCells,
                                   std::vector<CellCoord>& outMissing) {
    outCells.clear();
    outMissing.clear();
    if (!std::isfinite(centerX) || !std::isfinite(centerZ) || !std::isfinite(radius) ||
        !(radius > 0.0f)) {
        return;
    }
    const float radiusSq = radius * radius;
    for (const WorldCellEntry& entry : host.Index().cells) {
        const CellCoord coord = entry.coord;
        const glm::vec3 origin = CellOrigin(coord);
        bool touches = false;
        for (int row = 0; row < kTerrainTileGrid && !touches; ++row) {
            const float vz = origin.z + static_cast<float>(row) * kTerrainVertexPitch;
            const float dz = vz - centerZ;
            const float dzSq = dz * dz;
            if (dzSq > radiusSq) {
                continue;
            }
            for (int col = 0; col < kTerrainTileGrid; ++col) {
                const float vx = origin.x + static_cast<float>(col) * kTerrainVertexPitch;
                const float dx = vx - centerX;
                if (dx * dx + dzSq <= radiusSq) {
                    touches = true;
                    break;
                }
            }
        }
        if (!touches) {
            continue;
        }
        const TerrainTileData* tile = host.TerrainOf(coord);
        if (tile != nullptr && !host.TerrainEntityOf(coord).IsNull()) {
            outCells.push_back(coord);
        } else {
            outMissing.push_back(coord);
        }
    }
    std::sort(outCells.begin(), outCells.end());
    std::sort(outMissing.begin(), outMissing.end());
}

bool TerrainEdit::RaycastTerrain(TerrainSystem& terrain, const glm::vec3& origin,
                                 const glm::vec3& dir, TerrainRayHit& out) {
    out = TerrainRayHit{};
    gs::TerrainRayHit raw;
    if (!terrain.Raycast(origin, dir, raw)) {
        return false;
    }
    out.hit = raw.hit;
    out.point = raw.point;
    out.cell = raw.cell;
    out.height = raw.height;
    out.terrainEntity = raw.terrainEntity;
    out.worldCell = raw.worldCell;
    return true;
}

void TerrainEdit::GatherBrushCells(TerrainSystem& terrain, float centerX, float centerZ,
                                   float radius, std::vector<CellCoord>& outCells,
                                   std::vector<CellCoord>& outMissing) {
    terrain.GatherBrushCells(centerX, centerZ, radius, outCells, outMissing);
}

void TerrainEdit::GatherBrushCells(TerrainSystem& terrain, EntityId terrainEntity, float centerX,
                                   float centerZ, float radius, std::vector<CellCoord>& outCells,
                                   std::vector<CellCoord>& outMissing) {
    terrain.GatherBrushCellsFor(terrainEntity, centerX, centerZ, radius, outCells, outMissing);
}

void TerrainEdit::SetEnabled(bool enabled) noexcept {
    m_Impl->enabled = enabled;
    if (!enabled && !m_Impl->stroking) {
        m_Impl->available = false;
        m_Impl->reason.clear();
        m_Impl->hover = TerrainRayHit{};
        m_Impl->coverage.clear();
        m_Impl->missing.clear();
    }
}
bool TerrainEdit::IsEnabled() const noexcept { return m_Impl->enabled; }

void TerrainEdit::SetConfig(const TerrainEditConfig& config) {
    m_Impl->config = SanitizeConfig(config);
}
const TerrainEditConfig& TerrainEdit::Config() const noexcept { return m_Impl->config; }

bool TerrainEdit::BeginStroke(WorldHost& host, TerrainSystem* terrain,
                              const TerrainRayHit& hit) {
    Impl& d = *m_Impl;
    d.curHost = (terrain != nullptr && terrain->IsComponentMode()) ? nullptr : &host;
    d.curSystem = terrain;
    d.curTerrainEntity = terrain != nullptr ? terrain->ActiveTerrainEntity() : EntityId{};
    return BeginStrokeInternal(hit);
}

bool TerrainEdit::BeginStroke(TerrainSystem* terrain, const TerrainRayHit& hit) {
    Impl& d = *m_Impl;
    d.curHost = nullptr;
    d.curSystem = terrain;
    d.curTerrainEntity = terrain != nullptr ? terrain->ActiveTerrainEntity() : EntityId{};
    return BeginStrokeInternal(hit);
}

bool TerrainEdit::BeginStrokeInternal(const TerrainRayHit& hit) {
    Impl& d = *m_Impl;
    if (d.stroking || !hit.hit) {
        return false;
    }
    if (!std::isfinite(hit.point.x) || !std::isfinite(hit.point.z)) {
        return false;
    }
    const EntityId terrain = d.TargetOf(hit);
    if (d.curHost == nullptr && terrain.IsNull()) {
        d.available = false;
        d.reason = "未找到可编辑地形";
        return false;
    }
    std::vector<CellCoord> coverage;
    std::vector<CellCoord> missing;
    d.Gather(terrain, hit.point.x, hit.point.z, d.config.radius, coverage, missing);
    if (!missing.empty()) {
        d.coverage = std::move(coverage);
        d.missing = std::move(missing);
        d.available = false;
        d.reason = MissingReason(d.missing);
        return false;
    }
    if (coverage.empty()) {
        d.available = false;
        d.reason = "笔刷范围内无地形顶点";
        return false;
    }
    std::vector<Impl::StrokeCell> snapshots;
    snapshots.reserve(coverage.size());
    for (const CellCoord& coord : coverage) {
        const TerrainTileData* tile = d.TileOf(terrain, coord);
        if (tile == nullptr) {
            d.available = false;
            d.reason = std::format("覆盖不足：cell ({}, {}) 未驻留", coord.x, coord.y);
            return false;
        }
        Impl::StrokeCell cell;
        cell.coord = coord;
        cell.before = tile->heights;
        cell.beforeWeights = tile->weights;
        cell.beforeLayers = tile->layers;
        cell.beforeLayerCount = tile->layerCount;
        snapshots.push_back(cell);
    }
    d.strokeTerrainEntity = terrain;
    d.stroking = true;
    d.strokeBrush = d.config.brush;
    d.strokeLayer = std::clamp(d.config.layerIndex, 0, 3);
    d.strokeRadius = d.config.radius;
    d.strokeStrength = d.config.strength;
    d.flattenTarget =
        d.strokeBrush == BrushType::Flatten
            ? (d.config.flattenUseSampledHeight
                   ? (std::isfinite(hit.height) ? hit.height : 0.0f)
                   : d.config.flattenHeight)
            : 0.0f;
    d.strokeCells = std::move(snapshots);
    d.strokePins.clear();
    for (const Impl::StrokeCell& sc : d.strokeCells) {
        d.strokePins.push_back(sc.coord);
    }
    d.previewTimer = 0.0f;
    d.previewInvalidated = false;
    d.coverage = d.strokePins;
    d.missing.clear();
    d.available = true;
    d.reason.clear();
    d.SetPins(d.strokePins);
    GS_LOG_INFO("地形编辑: 开始{}笔刷（中心 ({:.2f},{:.2f}) 半径 {:.2f} 强度 {:.2f}，覆盖 {} cell）",
                TerrainBrushTypeName(d.strokeBrush), hit.point.x, hit.point.z, d.strokeRadius,
                d.strokeStrength, d.strokePins.size());
    return true;
}

bool TerrainEdit::ApplyStroke(WorldHost& host, TerrainSystem* terrain,
                              const TerrainRayHit& hit, float dt) {
    Impl& d = *m_Impl;
    d.curHost = (terrain != nullptr && terrain->IsComponentMode()) ? nullptr : &host;
    d.curSystem = terrain;
    d.curTerrainEntity = terrain != nullptr ? terrain->ActiveTerrainEntity() : EntityId{};
    return ApplyStrokeInternal(hit, dt);
}

bool TerrainEdit::ApplyStroke(TerrainSystem* terrain, const TerrainRayHit& hit, float dt) {
    Impl& d = *m_Impl;
    d.curHost = nullptr;
    d.curSystem = terrain;
    d.curTerrainEntity = terrain != nullptr ? terrain->ActiveTerrainEntity() : EntityId{};
    return ApplyStrokeInternal(hit, dt);
}

bool TerrainEdit::ApplyStrokeInternal(const TerrainRayHit& hit, float dt) {
    Impl& d = *m_Impl;
    if (!d.stroking) {
        return false;
    }
    if (!std::isfinite(dt) || !(dt > 0.0f) || !std::isfinite(hit.point.x) ||
        !std::isfinite(hit.point.z)) {
        return false;
    }
    const float centerX = hit.point.x;
    const float centerZ = hit.point.z;
    const EntityId terrain = d.strokeTerrainEntity;
    std::vector<CellCoord> coverage;
    std::vector<CellCoord> missing;
    d.Gather(terrain, centerX, centerZ, d.strokeRadius, coverage, missing);
    if (!missing.empty()) {
        d.coverage = std::move(coverage);
        d.missing = std::move(missing);
        d.available = false;
        d.reason = MissingReason(d.missing);
        return false;
    }
    if (coverage.empty()) {
        d.available = false;
        d.reason = "笔刷范围内无地形顶点";
        return false;
    }
    bool pinsChanged = false;
    for (const CellCoord& coord : coverage) {
        if (d.FindStrokeCell(coord) != nullptr) {
            continue;
        }
        const TerrainTileData* tile = d.TileOf(terrain, coord);
        if (tile == nullptr) {
            d.available = false;
            d.reason = std::format("覆盖不足：cell ({}, {}) 未驻留", coord.x, coord.y);
            return false;
        }
        Impl::StrokeCell cell;
        cell.coord = coord;
        cell.before = tile->heights;
        cell.beforeWeights = tile->weights;
        cell.beforeLayers = tile->layers;
        cell.beforeLayerCount = tile->layerCount;
        d.strokeCells.push_back(cell);
        pinsChanged = true;
    }
    if (pinsChanged) {
        std::sort(d.strokeCells.begin(), d.strokeCells.end(),
                  [](const Impl::StrokeCell& a, const Impl::StrokeCell& b) {
                      return a.coord < b.coord;
                  });
        d.strokePins.clear();
        for (const Impl::StrokeCell& sc : d.strokeCells) {
            d.strokePins.push_back(sc.coord);
        }
        d.SetPins(d.strokePins);
    }
    d.coverage = coverage;
    d.missing.clear();
    d.available = true;
    d.reason.clear();

    // 本步开始前的 tile 快照（跨 tile Smooth 读取与写回基准）；未在覆盖集内的邻 tile 读宿主当前值。
    std::unordered_map<CellCoord, TerrainTileData, CellCoordHash> stepTiles;
    stepTiles.reserve(coverage.size() * 2u + 1u);
    for (const CellCoord& coord : coverage) {
        const TerrainTileData* tile = d.TileOf(terrain, coord);
        if (tile == nullptr) {
            return false;
        }
        stepTiles.emplace(coord, *tile);
    }

    auto neighborHeight = [&d, &stepTiles, terrain](int gx, int gy, float fallback) -> float {
        const CellCoord cell{FloorDiv(gx, kTerrainCellQuads), FloorDiv(gy, kTerrainCellQuads)};
        const int col = gx - cell.x * kTerrainCellQuads;
        const int row = gy - cell.y * kTerrainCellQuads;
        const std::size_t index =
            static_cast<std::size_t>(row) * kTerrainTileGrid + static_cast<std::size_t>(col);
        if (const auto it = stepTiles.find(cell); it != stepTiles.end()) {
            return it->second.heights[index];
        }
        if (const TerrainTileData* tile = d.TileOf(terrain, cell)) {
            return tile->heights[index];
        }
        return fallback;
    };

    const float radiusSq = d.strokeRadius * d.strokeRadius;
    // 组件模式：资产网格顶点 (gx,gy) 对应世界网格 (gx+offGX, gy+offGY)；旧通道 offset 恒为 0。
    int offGX = 0;
    int offGY = 0;
    if (d.curHost == nullptr && d.curSystem != nullptr) {
        if (const Terrain* component = d.curSystem->TerrainFor(terrain); component != nullptr) {
            offGX = component->gridOffset.x * kTerrainCellQuads;
            offGY = component->gridOffset.y * kTerrainCellQuads;
        }
    }
    std::unordered_set<u64> seen;
    std::unordered_map<u64, float> newHeights;
    std::unordered_map<u64, std::array<u8, 4>> newWeights;
    for (const CellCoord& coord : coverage) {
        const TerrainTileData& tile = stepTiles.at(coord);
        const int baseGX = coord.x * kTerrainCellQuads;
        const int baseGY = coord.y * kTerrainCellQuads;
        for (int row = 0; row < kTerrainTileGrid; ++row) {
            for (int col = 0; col < kTerrainTileGrid; ++col) {
                const int gx = baseGX + col;
                const int gy = baseGY + row;
                const u64 key = GridVertexKey(gx, gy);
                if (!seen.insert(key).second) {
                    continue;
                }
                const float vx = static_cast<float>(gx + offGX) * kTerrainVertexPitch;
                const float vz = static_cast<float>(gy + offGY) * kTerrainVertexPitch;
                const float dx = vx - centerX;
                const float dz = vz - centerZ;
                if (!(dx * dx + dz * dz <= radiusSq)) {
                    continue;
                }
                const float falloff = TerrainBrushFalloff(std::sqrt(dx * dx + dz * dz), d.strokeRadius);
                if (!(falloff > 0.0f)) {
                    continue;
                }
                const std::size_t index =
                    static_cast<std::size_t>(row) * kTerrainTileGrid + static_cast<std::size_t>(col);
                if (d.strokeBrush == BrushType::PaintLayer) {
                    const float alpha =
                        std::clamp(d.strokeStrength * dt * falloff, 0.0f, 1.0f);
                    if (!(alpha > 0.0f)) {
                        continue;
                    }
                    std::array<float, 4> oldWeights{};
                    int oldSum = 0;
                    for (std::size_t layer = 0; layer < 4; ++layer) {
                        oldSum += tile.weights[index * 4u + layer];
                    }
                    if (oldSum <= 0) {
                        oldWeights[0] = 1.0f;
                    } else {
                        for (std::size_t layer = 0; layer < 4; ++layer) {
                            oldWeights[layer] =
                                static_cast<float>(tile.weights[index * 4u + layer]) /
                                static_cast<float>(oldSum);
                        }
                    }
                    std::array<float, 4> blended{};
                    for (int layer = 0; layer < 4; ++layer) {
                        const float target = (layer == d.strokeLayer) ? 1.0f : 0.0f;
                        blended[static_cast<std::size_t>(layer)] =
                            oldWeights[static_cast<std::size_t>(layer)] +
                            (target - oldWeights[static_cast<std::size_t>(layer)]) * alpha;
                    }
                    const int layerCount =
                        std::max(static_cast<int>(tile.layerCount), d.strokeLayer + 1);
                    const std::array<u8, 4> quantized =
                        QuantizeLayerWeights(blended, layerCount);
                    bool same = true;
                    for (std::size_t layer = 0; layer < 4; ++layer) {
                        if (quantized[layer] != tile.weights[index * 4u + layer]) {
                            same = false;
                            break;
                        }
                    }
                    if (!same) {
                        newWeights.emplace(key, quantized);
                    }
                    continue;
                }
                const float oldH = tile.heights[index];
                float neighborAverage = oldH;
                if (d.strokeBrush == BrushType::Smooth) {
                    const float neighbors[4] = {
                        neighborHeight(gx - 1, gy, oldH),
                        neighborHeight(gx + 1, gy, oldH),
                        neighborHeight(gx, gy - 1, oldH),
                        neighborHeight(gx, gy + 1, oldH),
                    };
                    bool same = true;
                    double sum = 0.0;
                    for (const float n : neighbors) {
                        if (!SameFloatBits(n, oldH)) {
                            same = false;
                        }
                        sum += static_cast<double>(n);
                    }
                    neighborAverage = same ? oldH : static_cast<float>(sum / 4.0);
                }
                const float newH = ApplyTerrainBrushToHeight(
                    d.strokeBrush, oldH, neighborAverage, falloff, d.strokeStrength, dt,
                    d.flattenTarget);
                if (!SameFloatBits(newH, oldH)) {
                    newHeights.emplace(key, newH);
                }
            }
        }
    }

    bool changedAny = false;
    for (const CellCoord& coord : coverage) {
        TerrainTileData tile = stepTiles.at(coord);
        const int baseGX = coord.x * kTerrainCellQuads;
        const int baseGY = coord.y * kTerrainCellQuads;
        bool tileChanged = false;
        if (d.strokeBrush == BrushType::PaintLayer) {
            const u8 targetLayerCount = static_cast<u8>(
                std::max(static_cast<int>(tile.layerCount), d.strokeLayer + 1));
            if (targetLayerCount != tile.layerCount) {
                for (int layer = static_cast<int>(tile.layerCount);
                     layer < static_cast<int>(targetLayerCount); ++layer) {
                    TerrainLayer& entry = tile.layers[static_cast<std::size_t>(layer)];
                    if (!std::isfinite(entry.uvScale) || !(entry.uvScale > 0.0f)) {
                        entry.uvScale = 8.0f;
                    }
                }
                tile.layerCount = targetLayerCount;
                tileChanged = true;
            }
            for (int row = 0; row < kTerrainTileGrid; ++row) {
                for (int col = 0; col < kTerrainTileGrid; ++col) {
                    const u64 key = GridVertexKey(baseGX + col, baseGY + row);
                    const auto it = newWeights.find(key);
                    if (it == newWeights.end()) {
                        continue;
                    }
                    const std::size_t index =
                        static_cast<std::size_t>(row) * kTerrainTileGrid +
                        static_cast<std::size_t>(col);
                    for (std::size_t layer = 0; layer < 4; ++layer) {
                        tile.weights[index * 4u + layer] = it->second[layer];
                    }
                    tileChanged = true;
                }
            }
        } else {
            for (int row = 0; row < kTerrainTileGrid; ++row) {
                for (int col = 0; col < kTerrainTileGrid; ++col) {
                    const u64 key = GridVertexKey(baseGX + col, baseGY + row);
                    const auto it = newHeights.find(key);
                    if (it == newHeights.end()) {
                        continue;
                    }
                    const std::size_t index =
                        static_cast<std::size_t>(row) * kTerrainTileGrid +
                        static_cast<std::size_t>(col);
                    tile.heights[index] = it->second;
                    tileChanged = true;
                }
            }
        }
        if (!tileChanged) {
            continue;
        }
        (void)d.SetTileData(terrain, coord, std::move(tile), false);
        changedAny = true;
    }
    if (changedAny) {
        d.previewTimer += dt;
        if (d.curSystem != nullptr && d.previewTimer >= kPreviewInvalidateInterval) {
            for (const Impl::StrokeCell& sc : d.strokeCells) {
                d.Invalidate(terrain, sc.coord);
            }
            d.previewTimer = 0.0f;
            d.previewInvalidated = true;
        }
    }
    return true;
}

bool TerrainEdit::EndStroke(WorldHost& host, TerrainSystem* terrain, UndoStack* undo) {
    Impl& d = *m_Impl;
    d.curHost = (terrain != nullptr && terrain->IsComponentMode()) ? nullptr : &host;
    d.curSystem = terrain;
    d.curTerrainEntity = terrain != nullptr ? terrain->ActiveTerrainEntity() : EntityId{};
    return EndStrokeInternal(undo);
}

bool TerrainEdit::EndStroke(TerrainSystem* terrain, UndoStack* undo) {
    Impl& d = *m_Impl;
    d.curHost = nullptr;
    d.curSystem = terrain;
    d.curTerrainEntity = terrain != nullptr ? terrain->ActiveTerrainEntity() : EntityId{};
    return EndStrokeInternal(undo);
}

bool TerrainEdit::EndStrokeInternal(UndoStack* undo) {
    Impl& d = *m_Impl;
    if (!d.stroking) {
        return false;
    }
    std::vector<TerrainBrushCommand::TileChange> changes;
    std::vector<CellCoord> changedCoords;
    const EntityId terrain = d.strokeTerrainEntity;
    for (const Impl::StrokeCell& sc : d.strokeCells) {
        const TerrainTileData* current = d.TileOf(terrain, sc.coord);
        if (current == nullptr) {
            continue;
        }
        const bool heightsSame =
            std::memcmp(current->heights.data(), sc.before.data(), sizeof(sc.before)) == 0;
        const bool weightsSame = current->weights == sc.beforeWeights &&
                                 current->layerCount == sc.beforeLayerCount &&
                                 current->layers == sc.beforeLayers;
        if (heightsSame && weightsSame) {
            continue;
        }
        TerrainBrushCommand::TileChange change;
        change.coord = sc.coord;
        change.before = sc.before;
        change.after = current->heights;
        change.beforeWeights = sc.beforeWeights;
        change.afterWeights = current->weights;
        change.beforeLayers = sc.beforeLayers;
        change.afterLayers = current->layers;
        change.beforeLayerCount = sc.beforeLayerCount;
        change.afterLayerCount = current->layerCount;
        changes.push_back(change);
        changedCoords.push_back(sc.coord);
    }
    if (!changes.empty()) {
        const std::string name = std::string("地形") + TerrainBrushTypeName(d.strokeBrush);
        if (undo != nullptr) {
            undo->Push(std::make_unique<TerrainBrushCommand>(
                d.curHost, d.curSystem, std::move(changes), name, terrain));
        }
        for (const CellCoord& coord : changedCoords) {
            d.MarkDirty(terrain, coord);
        }
        GS_LOG_INFO("地形编辑: 提交{}笔刷（{} cell{}）", name, changedCoords.size(),
                    undo != nullptr ? std::format("，撤销栈深度 {}", undo->UndoDepth()) : std::string{});
    }
    if (d.curSystem != nullptr) {
        if (d.previewInvalidated) {
            // 预览期可能已重建为中间态网格：即使净变化回退为 0，也要让全部预览 cell 重建。
            for (const Impl::StrokeCell& sc : d.strokeCells) {
                d.Invalidate(terrain, sc.coord);
            }
        } else {
            for (const CellCoord& coord : changedCoords) {
                d.Invalidate(terrain, coord);
            }
        }
    }
    d.SetPins({});
    const bool committed = !changedCoords.empty();
    d.ClearStrokeRuntime();
    return committed;
}

void TerrainEdit::CancelStroke(WorldHost* host, TerrainSystem* terrain) {
    Impl& d = *m_Impl;
    d.curHost = (host != nullptr && (terrain == nullptr || !terrain->IsComponentMode()))
                    ? host
                    : nullptr;
    d.curSystem = terrain;
    d.curTerrainEntity = terrain != nullptr ? terrain->ActiveTerrainEntity() : EntityId{};
    CancelStrokeInternal();
}

void TerrainEdit::CancelStroke(TerrainSystem* terrain) {
    Impl& d = *m_Impl;
    d.curHost = nullptr;
    d.curSystem = terrain;
    d.curTerrainEntity = terrain != nullptr ? terrain->ActiveTerrainEntity() : EntityId{};
    CancelStrokeInternal();
}

void TerrainEdit::CancelStrokeInternal() {
    Impl& d = *m_Impl;
    if (!d.stroking) {
        return;
    }
    std::vector<CellCoord> restored;
    const EntityId terrain = d.strokeTerrainEntity;
    if (d.curHost != nullptr || d.curSystem != nullptr) {
        for (const Impl::StrokeCell& sc : d.strokeCells) {
            const TerrainTileData* current = d.TileOf(terrain, sc.coord);
            if (current == nullptr) {
                continue;
            }
            TerrainTileData tile = *current;
            tile.heights = sc.before;
            tile.weights = sc.beforeWeights;
            tile.layers = sc.beforeLayers;
            tile.layerCount = sc.beforeLayerCount;
            (void)d.SetTileData(terrain, sc.coord, std::move(tile), false);
            restored.push_back(sc.coord);
        }
        if (d.curSystem != nullptr && d.previewInvalidated) {
            for (const Impl::StrokeCell& sc : d.strokeCells) {
                d.Invalidate(terrain, sc.coord);
            }
        }
        d.SetPins({});
    }
    GS_LOG_INFO("地形编辑: 取消{}笔刷（恢复 {} cell）", TerrainBrushTypeName(d.strokeBrush),
                restored.size());
    d.ClearStrokeRuntime();
}

void TerrainEdit::ResetRuntime() {
    Impl& d = *m_Impl;
    d.ClearStrokeRuntime();
    d.available = false;
    d.reason.clear();
    d.hover = TerrainRayHit{};
    d.coverage.clear();
    d.missing.clear();
    d.strokeBrush = BrushType::Raise;
    d.strokeRadius = 0.0f;
    d.strokeStrength = 0.0f;
    d.flattenTarget = 0.0f;
    d.strokeLayer = 0;
}

void TerrainEdit::Update(WorldHost* host, TerrainSystem* terrain, UndoStack* undo,
                         const TerrainEditInput& input) {
    Impl& d = *m_Impl;
    d.curHost = (host != nullptr && (terrain == nullptr || !terrain->IsComponentMode()))
                    ? host
                    : nullptr;
    d.curSystem = terrain;
    d.curTerrainEntity = terrain != nullptr ? terrain->ActiveTerrainEntity() : EntityId{};
    UpdateInternal(undo, input);
}

void TerrainEdit::Update(TerrainSystem* terrain, UndoStack* undo, const TerrainEditInput& input) {
    Impl& d = *m_Impl;
    d.curHost = nullptr;
    d.curSystem = terrain;
    d.curTerrainEntity = terrain != nullptr ? terrain->ActiveTerrainEntity() : EntityId{};
    UpdateInternal(undo, input);
}

void TerrainEdit::UpdateInternal(UndoStack* undo, const TerrainEditInput& input) {
    Impl& d = *m_Impl;
    d.available = false;
    d.reason.clear();
    d.hover = TerrainRayHit{};
    d.coverage.clear();
    d.missing.clear();

    const bool contextReady =
        d.curHost != nullptr
            ? d.curHost->IsOpen()
            : (d.curSystem != nullptr &&
               (d.curSystem->ActiveTerrain() != nullptr || d.curSystem->TerrainCount() > 0));
    if (!d.enabled) {
        if (d.stroking) {
            CancelStrokeInternal();
        }
        return;
    }
    if (!input.worldMode) {
        d.reason = "请选中带 Terrain 组件的实体";
        if (d.stroking) {
            CancelStrokeInternal();
        }
        return;
    }
    if (!contextReady) {
        d.reason = "未绑定可编辑地形";
        if (d.stroking) {
            CancelStrokeInternal();
        }
        return;
    }
    if (!input.editable) {
        d.reason = "播放中不可雕刻";
        if (d.stroking) {
            CancelStrokeInternal();
        }
        return;
    }
    if (!input.view3D) {
        d.reason = "地形雕刻需切换到 3D 视图";
        if (d.stroking) {
            CancelStrokeInternal();
        }
        return;
    }

    if (input.pointerInView && input.hasRay) {
        TerrainRayHit hit;
        if (d.Raycast(input.rayOrigin, input.rayDir, hit)) {
            // 多地形并存：笔刷以射线命中的地形实体为目标（不依赖当前选区/活动地形）。
            const EntityId target = d.TargetOf(hit);
            if (d.curHost == nullptr && target.IsNull()) {
                d.reason = "未找到可编辑地形";
            } else {
                if (d.curHost == nullptr && hit.terrainEntity.IsNull()) {
                    hit.terrainEntity = target;
                }
                d.hover = hit;
                d.Gather(target, hit.point.x, hit.point.z, d.config.radius, d.coverage, d.missing);
                if (!d.missing.empty()) {
                    d.reason = MissingReason(d.missing);
                } else if (d.coverage.empty()) {
                    d.reason = "笔刷范围内无地形顶点";
                } else {
                    d.available = true;
                }
            }
        } else {
            d.reason = "指针未命中已驻留地形";
        }
    } else {
        d.reason = input.pointerInView ? "无法生成相机射线" : "指针不在场景视图内";
    }

    const float dt = (std::isfinite(input.dt) && input.dt > 0.0f)
                         ? std::min(input.dt, kMaxFrameDt)
                         : 0.0f;
    if (d.stroking) {
        if (input.altHeld) {
            CancelStrokeInternal();
            return;
        }
        if (!input.primaryDown) {
            (void)EndStrokeInternal(undo);
            return;
        }
        if (d.hover.hit && d.available && dt > 0.0f) {
            (void)ApplyStrokeInternal(d.hover, dt);
        }
        return;
    }
    if (input.primaryPressed && !input.altHeld && d.available) {
        if (BeginStrokeInternal(d.hover)) {
            if (dt > 0.0f) {
                (void)ApplyStrokeInternal(d.hover, dt);
            }
            if (!input.primaryDown) {
                (void)EndStrokeInternal(undo);
            }
        }
    }
}

bool TerrainEdit::IsStroking() const noexcept { return m_Impl->stroking; }
const TerrainRayHit& TerrainEdit::HoverHit() const noexcept { return m_Impl->hover; }
bool TerrainEdit::IsAvailable() const noexcept { return m_Impl->available; }
const std::string& TerrainEdit::UnavailableReason() const noexcept { return m_Impl->reason; }
const std::vector<CellCoord>& TerrainEdit::CoverageCells() const noexcept {
    return m_Impl->coverage;
}
const std::vector<CellCoord>& TerrainEdit::MissingCells() const noexcept {
    return m_Impl->missing;
}
const std::vector<CellCoord>& TerrainEdit::StrokePins() const noexcept {
    return m_Impl->strokePins;
}

} // namespace gs::editor

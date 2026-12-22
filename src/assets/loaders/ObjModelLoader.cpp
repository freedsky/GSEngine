#include "assets/loaders/ObjModelLoader.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "core/Log.h"
#include "platform/FileSystem.h"

namespace gs {
namespace {

struct MtlEntry {
    std::string name;
    glm::vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    std::string textureRef;      // 原始引用（模型目录相对）
    std::string texturePath;     // 解析后（资源根相对或绝对）
    bool hasDiffuse = false;
    bool hasAlpha = false;
};

struct RawCorner {
    int position = 0;   // 1-based / 负索引的相对值（解析期保留原值，构建期按总数归一）
    int texcoord = -1;  // -1 = 缺
    int normal = -1;
};

struct RawTriangle {
    RawCorner corners[3];
    std::string material;   // 空 = default
};

struct ResolvedTriangle {
    u32 p[3] = {0, 0, 0};
    int t[3] = {-1, -1, -1};
    int n[3] = {-1, -1, -1};
};

struct VertexKey {
    u32 position = 0;
    int texcoord = -1;
    int normal = -2;   // -2 = 需要计算法线（与任何文件法线索引都不同）
    u32 material = 0;
};

struct VertexKeyHash {
    [[nodiscard]] std::size_t operator()(const VertexKey& key) const noexcept {
        std::size_t h = static_cast<std::size_t>(key.position) * 1099511628211ull;
        h ^= static_cast<std::size_t>(static_cast<u32>(key.texcoord)) + 0x9e3779b9u + (h << 6) +
             (h >> 2);
        h ^= static_cast<std::size_t>(static_cast<u32>(key.normal)) + 0x9e3779b9u + (h << 6) +
             (h >> 2);
        h ^= static_cast<std::size_t>(key.material) + 0x9e3779b9u + (h << 6) + (h >> 2);
        return h;
    }
};

bool operator==(const VertexKey& a, const VertexKey& b) noexcept {
    return a.position == b.position && a.texcoord == b.texcoord && a.normal == b.normal &&
           a.material == b.material;
}

int ResolveIndex(int raw, std::size_t count) noexcept {
    if (raw > 0) {
        return raw - 1;
    }
    if (raw < 0) {
        return static_cast<int>(count) + raw;
    }
    return -1;
}

bool ParseInt(std::string_view text, int& out) noexcept {
    if (text.empty()) {
        return false;
    }
    int value = 0;
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end) {
        return false;
    }
    out = value;
    return true;
}

bool ParseFloats(std::string_view text, float* out, int count) {
    std::istringstream stream{std::string(text)};
    for (int i = 0; i < count; ++i) {
        if (!(stream >> out[i])) {
            return false;
        }
    }
    return true;
}

// 解析 "v" / "v/vt" / "v//vn" / "v/vt/vn"；索引原样保留（构建期归一）。
bool ParseCorner(std::string_view token, RawCorner& out) {
    out = RawCorner{};
    std::string_view parts[3];
    int partCount = 0;
    std::size_t start = 0;
    while (partCount < 3) {
        const std::size_t slash = token.find('/', start);
        if (slash == std::string_view::npos) {
            parts[partCount++] = token.substr(start);
            break;
        }
        parts[partCount++] = token.substr(start, slash - start);
        start = slash + 1;
        if (partCount == 3) {
            return false;
        }
    }
    if (partCount == 0 || parts[0].empty() || !ParseInt(parts[0], out.position) ||
        out.position == 0) {
        return false;
    }
    if (partCount >= 2 && !parts[1].empty()) {
        if (!ParseInt(parts[1], out.texcoord) || out.texcoord == 0) {
            return false;
        }
    }
    if (partCount >= 3 && !parts[2].empty()) {
        if (!ParseInt(parts[2], out.normal) || out.normal == 0) {
            return false;
        }
    }
    return true;
}

std::string Trim(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && static_cast<unsigned char>(text[begin]) <= ' ') {
        ++begin;
    }
    while (end > begin && static_cast<unsigned char>(text[end - 1]) <= ' ') {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

// 归一化后的平滑法线：同一位置、与参考面法线夹角 ≤ 60° 的相邻面按面积加权平均。
// 立方体等硬边在默认 60° 阈值下保持棱角；球面/曲面保持平滑。
glm::vec3 ComputeSmoothNormal(u32 positionIndex, u32 referenceTriangle,
                              const std::vector<glm::vec3>& positions,
                              const std::vector<ResolvedTriangle>& triangles,
                              const std::vector<glm::vec3>& faceNormals,
                              const std::vector<std::vector<u32>>& positionTriangles) {
    const glm::vec3 reference = faceNormals[referenceTriangle];
    glm::vec3 sum{0.0f};
    const auto& incident = positionTriangles[positionIndex];
    for (const u32 triIndex : incident) {
        const glm::vec3& other = faceNormals[triIndex];
        if (glm::dot(reference, other) < 0.5f) {   // cos(60°) = 0.5
            continue;
        }
        const ResolvedTriangle& tri = triangles[triIndex];
        const glm::vec3 e1 = positions[tri.p[1]] - positions[tri.p[0]];
        const glm::vec3 e2 = positions[tri.p[2]] - positions[tri.p[0]];
        sum += other * (0.5f * glm::length(glm::cross(e1, e2)));
    }
    const float length = glm::length(sum);
    if (!(length > 1.0e-8f)) {
        return glm::vec3{0.0f, 1.0f, 0.0f};
    }
    return sum / length;
}

// 解析 MTL 文本到 name → MtlEntry。
void ParseMtlText(std::string_view text, std::unordered_map<std::string, MtlEntry>& out) {
    std::string currentName;
    MtlEntry* current = nullptr;
    std::size_t lineStart = 0;
    while (lineStart <= text.size()) {
        const std::size_t lineEnd = text.find('\n', lineStart);
        const std::string_view rawLine =
            text.substr(lineStart, lineEnd == std::string_view::npos ? std::string_view::npos
                                                                     : lineEnd - lineStart);
        lineStart = lineEnd == std::string_view::npos ? text.size() + 1 : lineEnd + 1;

        const std::string line = Trim(rawLine);   // 去 \r 与首尾空白
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const std::size_t space = line.find_first_of(" \t");
        const std::string directive = line.substr(0, space);
        const std::string rest =
            space == std::string::npos ? std::string{} : Trim(std::string_view(line).substr(space));

        if (directive == "newmtl") {
            currentName = rest;
            if (currentName.empty()) {
                current = nullptr;
                continue;
            }
            current = &out[currentName];
            current->name = currentName;
            continue;
        }
        if (current == nullptr) {
            continue;
        }
        if (directive == "Kd") {
            float r = 1.0f;
            float g = 1.0f;
            float b = 1.0f;
            const float rgb[3] = {r, g, b};
            float parsed[3] = {r, g, b};
            if (ParseFloats(rest, parsed, 3)) {
                (void)rgb;
                current->tint = glm::vec4{std::clamp(parsed[0], 0.0f, 1.0f),
                                          std::clamp(parsed[1], 0.0f, 1.0f),
                                          std::clamp(parsed[2], 0.0f, 1.0f), current->tint.a};
                current->hasDiffuse = true;
            }
        } else if (directive == "d") {
            float alpha = 1.0f;
            if (ParseFloats(rest, &alpha, 1)) {
                current->tint.a = std::clamp(alpha, 0.0f, 1.0f);
                current->hasAlpha = true;
            }
        } else if (directive == "Tr") {
            float transparency = 0.0f;
            if (!current->hasAlpha && ParseFloats(rest, &transparency, 1)) {
                current->tint.a = std::clamp(1.0f - transparency, 0.0f, 1.0f);
            }
        } else if (directive == "map_Kd") {
            // 只取最后一个空白分段（跳过 -s / -o 等纹理选项）。
            std::size_t last = rest.find_last_of(" \t");
            std::string path = last == std::string::npos ? rest : rest.substr(last + 1);
            if (!path.empty()) {
                current->textureRef = std::move(path);
            }
        }
    }
}

class ObjModelLoader final : public IModelLoader {
public:
    [[nodiscard]] const char* Name() const noexcept override { return "OBJ"; }

    [[nodiscard]] bool CanLoad(std::string_view absolutePath) const noexcept override {
        return model_util::ExtensionOf(absolutePath) == ".obj";
    }

    [[nodiscard]] std::optional<ModelData> Load(std::string_view absolutePath,
                                                std::string_view assetsRoot,
                                                const ModelImportSettings& settings) override {
        const std::string path = model_util::NormalizePath(absolutePath);
        const auto text = FileSystem::ReadText(path);
        if (!text) {
            GS_LOG_ERROR("OBJ 导入: 读取文件失败 {}", path);
            return std::nullopt;
        }

        std::vector<glm::vec3> positions;
        std::vector<glm::vec2> texcoords;
        std::vector<glm::vec3> normals;
        std::vector<RawTriangle> rawTriangles;
        std::vector<std::string> mtlLibs;

        std::string currentMaterial;
        bool sawIgnoredFeature = false;

        // 逐行解析。
        const std::string& content = *text;
        std::size_t lineStart = 0;
        while (lineStart <= content.size()) {
            const std::size_t lineEnd = content.find('\n', lineStart);
            const std::string_view rawLine =
                std::string_view(content).substr(
                    lineStart, lineEnd == std::string::npos ? std::string::npos
                                                             : lineEnd - lineStart);
            lineStart = lineEnd == std::string::npos ? content.size() + 1 : lineEnd + 1;

            std::string line = Trim(rawLine);
            if (line.empty() || line[0] == '#') {
                continue;
            }
            const std::size_t comment = line.find('#');
            if (comment != std::string::npos) {
                line = Trim(std::string_view(line).substr(0, comment));
                if (line.empty()) {
                    continue;
                }
            }

            const std::size_t space = line.find_first_of(" \t");
            const std::string directive = line.substr(0, space);
            const std::string rest =
                space == std::string::npos ? std::string{}
                                           : Trim(std::string_view(line).substr(space));

            if (directive == "v") {
                glm::vec3 p{0.0f};
                if (!ParseFloats(rest, &p.x, 3)) {
                    GS_LOG_ERROR("OBJ 导入: 顶点行格式错误: {}", line);
                    return std::nullopt;
                }
                positions.push_back(p);
            } else if (directive == "vt") {
                const float uv[2] = {0.0f, 0.0f};
                float parsedUv[2] = {uv[0], uv[1]};
                if (!ParseFloats(rest, parsedUv, 1)) {
                    GS_LOG_ERROR("OBJ 导入: 纹理坐标行格式错误: {}", line);
                    return std::nullopt;
                }
                float v = 0.0f;
                if (!ParseFloats(rest, parsedUv, 2)) {
                    v = 0.0f;   // 只给了 u（1D 纹理坐标）
                } else {
                    v = parsedUv[1];
                }
                texcoords.emplace_back(parsedUv[0], v);
            } else if (directive == "vn") {
                glm::vec3 n{0.0f};
                if (!ParseFloats(rest, &n.x, 3)) {
                    GS_LOG_ERROR("OBJ 导入: 法线行格式错误: {}", line);
                    return std::nullopt;
                }
                normals.push_back(n);
            } else if (directive == "f") {
                std::vector<RawCorner> corners;
                std::size_t cursor = 0;
                while (cursor < rest.size()) {
                    while (cursor < rest.size() &&
                           static_cast<unsigned char>(rest[cursor]) <= ' ') {
                        ++cursor;
                    }
                    if (cursor >= rest.size()) {
                        break;
                    }
                    std::size_t end = cursor;
                    while (end < rest.size() && static_cast<unsigned char>(rest[end]) > ' ') {
                        ++end;
                    }
                    RawCorner corner;
                    if (!ParseCorner(std::string_view(rest).substr(cursor, end - cursor), corner)) {
                        GS_LOG_ERROR("OBJ 导入: 面顶点 '{}' 无法解析: {}",
                                     rest.substr(cursor, end - cursor), line);
                        return std::nullopt;
                    }
                    corners.push_back(corner);
                    cursor = end;
                }
                if (corners.size() < 3) {
                    GS_LOG_WARN("OBJ 导入: 忽略少于 3 个顶点的面: {}", line);
                    continue;
                }
                // 扇形三角化（凸多边形标准做法；凹面与 n-gon 的稳健三角化不在 MVP 范围）。
                for (std::size_t i = 1; i + 1 < corners.size(); ++i) {
                    RawTriangle tri;
                    tri.corners[0] = corners[0];
                    tri.corners[1] = corners[i];
                    tri.corners[2] = corners[i + 1];
                    tri.material = currentMaterial;
                    rawTriangles.push_back(tri);
                }
            } else if (directive == "usemtl") {
                currentMaterial = rest;
            } else if (directive == "mtllib") {
                if (!rest.empty()) {
                    mtlLibs.push_back(rest);
                }
            } else if (directive == "o" || directive == "g" || directive == "s") {
                // 对象/组/平滑组：MVP 不建节点树，法线按几何重算与平滑角处理。
            } else if (directive == "vp" || directive == "mg" || directive == "bevel" ||
                       directive == "c_interp" || directive == "d_interp" || directive == "lod" ||
                       directive == "shadow_obj" || directive == "trace_obj" ||
                       directive == "ctech" || directive == "stech" || directive == "usemap") {
                sawIgnoredFeature = true;
            }
        }
        if (sawIgnoredFeature) {
            GS_LOG_WARN("OBJ 导入: '{}' 含未支持的指令（曲线/采样细节等），已忽略", path);
        }
        if (positions.empty() || rawTriangles.empty()) {
            GS_LOG_ERROR("OBJ 导入: '{}' 没有顶点或三角形（顶点 {}，三角形 {}）", path,
                         positions.size(), rawTriangles.size());
            return std::nullopt;
        }

        // 读取 mtllib（可选；相对模型目录；缺失只告警）。
        std::unordered_map<std::string, MtlEntry> mtlEntries;
        for (const std::string& rawLib : mtlLibs) {
            // mtllib 行可跟多个文件；优先整串当文件名，找不到再按空白拆分。
            std::vector<std::string> candidates;
            candidates.push_back(rawLib);
            {
                std::size_t cursor = 0;
                while (cursor < rawLib.size()) {
                    while (cursor < rawLib.size() &&
                           static_cast<unsigned char>(rawLib[cursor]) <= ' ') {
                        ++cursor;
                    }
                    if (cursor >= rawLib.size()) {
                        break;
                    }
                    std::size_t end = cursor;
                    while (end < rawLib.size() && static_cast<unsigned char>(rawLib[end]) > ' ') {
                        ++end;
                    }
                    candidates.push_back(rawLib.substr(cursor, end - cursor));
                    cursor = end;
                }
            }
            bool loaded = false;
            for (const std::string& candidate : candidates) {
                const std::string mtlPath =
                    model_util::ResolveAbsolute(candidate, model_util::DirectoryOf(path));
                const auto mtlText = FileSystem::ReadText(mtlPath);
                if (mtlText) {
                    ParseMtlText(*mtlText, mtlEntries);
                    loaded = true;
                    break;
                }
            }
            if (!loaded) {
                GS_LOG_WARN("OBJ 导入: 找不到材质库 '{}'（相对 {}），材质按默认白色处理", rawLib,
                            model_util::DirectoryOf(path));
            }
        }

        // 归一化索引并校验越界。
        std::vector<ResolvedTriangle> triangles;
        triangles.reserve(rawTriangles.size());
        for (const RawTriangle& raw : rawTriangles) {
            ResolvedTriangle tri;
            for (int c = 0; c < 3; ++c) {
                const RawCorner& corner = raw.corners[c];
                const int p = ResolveIndex(corner.position, positions.size());
                if (p < 0 || static_cast<std::size_t>(p) >= positions.size()) {
                    GS_LOG_ERROR("OBJ 导入: '{}' 顶点索引 {} 越界（顶点数 {}）", path,
                                 corner.position, positions.size());
                    return std::nullopt;
                }
                tri.p[c] = static_cast<u32>(p);

                if (corner.texcoord >= 0) {
                    const int t = ResolveIndex(corner.texcoord, texcoords.size());
                    if (t < 0 || static_cast<std::size_t>(t) >= texcoords.size()) {
                        GS_LOG_ERROR("OBJ 导入: '{}' 纹理坐标索引 {} 越界（vt 数 {}）", path,
                                     corner.texcoord, texcoords.size());
                        return std::nullopt;
                    }
                    tri.t[c] = t;
                }
                if (corner.normal >= 0) {
                    const int n = ResolveIndex(corner.normal, normals.size());
                    if (n < 0 || static_cast<std::size_t>(n) >= normals.size()) {
                        GS_LOG_ERROR("OBJ 导入: '{}' 法线索引 {} 越界（vn 数 {}）", path,
                                     corner.normal, normals.size());
                        return std::nullopt;
                    }
                    tri.n[c] = n;
                }
            }
            triangles.push_back(tri);
        }

        // ---- 材质表：按首次出现顺序分配下标（default 总是 0 号，若被用到）----
        ModelData model;
        std::unordered_map<std::string, u32> materialIndex;
        std::unordered_map<std::string, bool> warnedUnknownMaterial;
        const auto EnsureMaterial = [&](const std::string& name) -> u32 {
            const std::string key = name.empty() ? "default" : name;
            if (const auto it = materialIndex.find(key); it != materialIndex.end()) {
                return it->second;
            }
            ModelMaterial material;
            material.name = key;
            if (const auto it = mtlEntries.find(key); it != mtlEntries.end()) {
                material.tint = it->second.tint;
                if (!it->second.textureRef.empty()) {
                    material.texturePath = model_util::ResolveTextureReference(
                        path, assetsRoot, it->second.textureRef);
                }
            } else if (key != "default" && warnedUnknownMaterial.emplace(key, true).second) {
                GS_LOG_WARN("OBJ 导入: 材质 '{}' 未在 mtllib 中定义，按默认白色处理", key);
            }
            const u32 index = static_cast<u32>(model.materials.size());
            model.materials.push_back(std::move(material));
            materialIndex.emplace(key, index);
            return index;
        };

        // ---- 面法线与按位置邻接（仅需要计算法线时使用）----
        bool needComputedNormals = false;
        for (const ResolvedTriangle& tri : triangles) {
            for (int c = 0; c < 3; ++c) {
                if (settings.normals == ModelImportSettings::NormalMode::Calculate ||
                    (settings.normals == ModelImportSettings::NormalMode::Auto && tri.n[c] < 0)) {
                    needComputedNormals = true;
                }
            }
        }
        std::vector<glm::vec3> faceNormals(triangles.size(), glm::vec3{0.0f, 1.0f, 0.0f});
        std::vector<std::vector<u32>> positionTriangles;
        if (needComputedNormals) {
            positionTriangles.resize(positions.size());
            for (std::size_t i = 0; i < triangles.size(); ++i) {
                const ResolvedTriangle& tri = triangles[i];
                const glm::vec3 e1 = positions[tri.p[1]] - positions[tri.p[0]];
                const glm::vec3 e2 = positions[tri.p[2]] - positions[tri.p[0]];
                const glm::vec3 cross = glm::cross(e1, e2);
                const float length = glm::length(cross);
                // 退化三角形（零面积）：法线留零，构建顶点时会回退 (0,1,0)。
                faceNormals[i] = length > 1.0e-12f ? cross / length : glm::vec3{0.0f};
                positionTriangles[tri.p[0]].push_back(static_cast<u32>(i));
                positionTriangles[tri.p[1]].push_back(static_cast<u32>(i));
                positionTriangles[tri.p[2]].push_back(static_cast<u32>(i));
            }
        }

        // ---- 构建顶点 / 索引 ----
        std::unordered_map<VertexKey, u32, VertexKeyHash> vertexMap;
        std::unordered_map<u32, std::size_t> subMeshByMaterial;   // materialIndex → subMeshes 下标
        glm::vec3 boundsMin{std::numeric_limits<float>::max()};
        glm::vec3 boundsMax{std::numeric_limits<float>::lowest()};
        bool anyVertex = false;

        for (std::size_t triIndex = 0; triIndex < triangles.size(); ++triIndex) {
            const ResolvedTriangle& tri = triangles[triIndex];
            const u32 material = EnsureMaterial(rawTriangles[triIndex].material);

            auto subIt = subMeshByMaterial.find(material);
            if (subIt == subMeshByMaterial.end()) {
                ModelSubMesh subMesh;
                subMesh.materialIndex = material;
                subMesh.localTransform = glm::mat4(1.0f);
                subIt = subMeshByMaterial.emplace(material, model.subMeshes.size()).first;
                model.subMeshes.push_back(std::move(subMesh));
            }
            MeshData& meshData = model.subMeshes[subIt->second].mesh;

            for (int c = 0; c < 3; ++c) {
                const bool computeNormal =
                    settings.normals == ModelImportSettings::NormalMode::Calculate ||
                    (settings.normals == ModelImportSettings::NormalMode::Auto && tri.n[c] < 0) ||
                    (tri.n[c] >= 0 && glm::length(normals[static_cast<std::size_t>(tri.n[c])]) <
                                          1.0e-8f &&
                     settings.normals != ModelImportSettings::NormalMode::None);
                VertexKey key;
                key.position = tri.p[c];
                key.texcoord = tri.t[c];
                key.normal = computeNormal ? -2 : tri.n[c];
                key.material = material;

                u32 vertexIndex = 0;
                if (const auto found = vertexMap.find(key); found != vertexMap.end()) {
                    vertexIndex = found->second;
                } else {
                    if (meshData.vertices.size() >= static_cast<std::size_t>(0xFFFFFFFFu)) {
                        GS_LOG_ERROR("OBJ 导入: 顶点数量超出 u32 上限");
                        return std::nullopt;
                    }
                    MeshVertex vertex;
                    vertex.position = positions[tri.p[c]] * settings.scale;

                    if (key.texcoord >= 0) {
                        const glm::vec2 raw = texcoords[static_cast<std::size_t>(key.texcoord)];
                        // OBJ vt 以左下为原点；GSEngine 采样约定 v=0 是图像顶行 → 先转置。
                        float v = 1.0f - raw.y;
                        if (settings.flipV) {
                            v = 1.0f - v;
                        }
                        vertex.uv = glm::vec2{raw.x, v};
                    } else {
                        vertex.uv = glm::vec2{0.0f, 0.0f};
                    }

                    if (computeNormal) {
                        vertex.normal = ComputeSmoothNormal(tri.p[c], static_cast<u32>(triIndex),
                                                            positions, triangles, faceNormals,
                                                            positionTriangles);
                    } else if (key.normal >= 0) {
                        const glm::vec3& rawNormal = normals[static_cast<std::size_t>(key.normal)];
                        const float len = glm::length(rawNormal);
                        vertex.normal = len > 1.0e-8f ? rawNormal / len
                                                      : glm::vec3{0.0f, 1.0f, 0.0f};
                    } else {
                        // NormalMode::None 且文件没有法线：常数法线（避免零向量）。
                        vertex.normal = glm::vec3{0.0f, 1.0f, 0.0f};
                    }

                    boundsMin = glm::min(boundsMin, vertex.position);
                    boundsMax = glm::max(boundsMax, vertex.position);
                    anyVertex = true;

                    vertexIndex = static_cast<u32>(meshData.vertices.size());
                    meshData.vertices.push_back(vertex);
                    vertexMap.emplace(key, vertexIndex);
                }
                meshData.indices.push_back(vertexIndex);
            }
        }

        if (!anyVertex || model.subMeshes.empty()) {
            GS_LOG_ERROR("OBJ 导入: '{}' 未生成任何网格", path);
            return std::nullopt;
        }
        if (model.subMeshes.size() > 1) {
            // 每个材质一个子网格（与 glTF 的 primitive 拆分口径一致）。
            std::size_t totalIndices = 0;
            for (const auto& sub : model.subMeshes) {
                totalIndices += sub.mesh.indices.size();
            }
            GS_LOG_INFO("OBJ 导入: '{}' 解析出 {} 个材质子网格 / {} 个索引", path,
                        model.subMeshes.size(), totalIndices);
        }
        model.boundsMin = boundsMin;
        model.boundsMax = boundsMax;
        return model;
    }
};

} // namespace

std::unique_ptr<IModelLoader> CreateObjModelLoader() {
    return std::make_unique<ObjModelLoader>();
}

} // namespace gs

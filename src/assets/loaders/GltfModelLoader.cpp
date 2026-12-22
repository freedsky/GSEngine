#include "assets/loaders/GltfModelLoader.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "assets/loaders/StbImageLoader.h"
#include "core/Log.h"
#include "platform/FileSystem.h"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#pragma warning(disable : 4996)   // cgltf 使用 strcpy/strncpy，第三方实现不告警
#endif
#define CGLTF_IMPLEMENTATION
#include <cgltf/cgltf.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace gs {
namespace {

// 掉给 cgltf 的文件回调走 FileSystem（UTF-8 路径，Windows 下支持中文目录与文件名）。
// 返回内存由 cgltf 的 release 回调释放（与 malloc/free 配对）。
cgltf_result CustomFileRead(const cgltf_memory_options* /*memoryOptions*/,
                            const cgltf_file_options* /*fileOptions*/, const char* path,
                            cgltf_size* size, void** data) {
    if (path == nullptr || size == nullptr || data == nullptr) {
        return cgltf_result_invalid_options;
    }
    const auto bytes = FileSystem::ReadBinary(path);
    if (!bytes) {
        return cgltf_result_file_not_found;
    }
    *size = 0;
    *data = nullptr;
    if (bytes->empty()) {
        return cgltf_result_success;
    }
    void* buffer = std::malloc(bytes->size());
    if (buffer == nullptr) {
        return cgltf_result_out_of_memory;
    }
    std::memcpy(buffer, bytes->data(), bytes->size());
    *size = static_cast<cgltf_size>(bytes->size());
    *data = buffer;
    return cgltf_result_success;
}

void CustomFileRelease(const cgltf_memory_options* /*memoryOptions*/,
                       const cgltf_file_options* /*fileOptions*/, void* data,
                       cgltf_size /*size*/) {
    std::free(data);
}

const char* ResultName(cgltf_result result) noexcept {
    switch (result) {
        case cgltf_result_success: return "success";
        case cgltf_result_data_too_short: return "data_too_short";
        case cgltf_result_unknown_format: return "unknown_format";
        case cgltf_result_invalid_json: return "invalid_json";
        case cgltf_result_invalid_gltf: return "invalid_gltf";
        case cgltf_result_invalid_options: return "invalid_options";
        case cgltf_result_file_not_found: return "file_not_found";
        case cgltf_result_io_error: return "io_error";
        case cgltf_result_out_of_memory: return "out_of_memory";
        case cgltf_result_legacy_gltf: return "legacy_gltf";
        default: return "unknown";
    }
}

std::vector<u8> DecodeBase64(std::string_view input) {
    auto decodeChar = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::vector<u8> out;
    out.reserve(input.size() * 3 / 4);
    int value = 0;
    int bits = -8;
    for (const char c : input) {
        if (c == '=') {
            break;
        }
        const int digit = decodeChar(c);
        if (digit < 0) {
            continue;   // 忽略换行/空白
        }
        value = (value << 6) | digit;
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<u8>((value >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return out;
}

std::string PercentDecode(std::string_view input) {
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '%' && i + 2 < input.size()) {
            const int hi = hex(input[i + 1]);
            const int lo = hex(input[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(input[i]);
    }
    return out;
}

const cgltf_accessor* FindAttribute(const cgltf_primitive& primitive,
                                    cgltf_attribute_type type, cgltf_int index) {
    if (primitive.attributes == nullptr) {
        return nullptr;
    }
    for (cgltf_size i = 0; i < primitive.attributes_count; ++i) {
        const cgltf_attribute& attribute = primitive.attributes[i];
        if (attribute.type == type && attribute.index == index) {
            return attribute.data;
        }
    }
    return nullptr;
}

bool ReadAccessor(const cgltf_accessor* accessor, cgltf_size index, float* out,
                  cgltf_size components) {
    if (accessor == nullptr || index >= accessor->count) {
        return false;
    }
    float values[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    if (!cgltf_accessor_read_float(accessor, index, values, 4)) {
        return false;
    }
    for (cgltf_size i = 0; i < components && i < 4; ++i) {
        out[i] = values[i];
    }
    return true;
}

glm::mat4 ToGlmMatrix(const cgltf_float m[16]) {
    glm::mat4 out{1.0f};
    std::memcpy(&out[0][0], m, sizeof(float) * 16);
    return out;
}

class GltfModelLoader final : public IModelLoader {
public:
    [[nodiscard]] const char* Name() const noexcept override { return "glTF"; }

    [[nodiscard]] bool CanLoad(std::string_view absolutePath) const noexcept override {
        const std::string ext = model_util::ExtensionOf(absolutePath);
        return ext == ".gltf" || ext == ".glb";
    }

    [[nodiscard]] std::optional<ModelData> Load(std::string_view absolutePath,
                                                std::string_view assetsRoot,
                                                const ModelImportSettings& settings) override {
        const std::string path = model_util::NormalizePath(absolutePath);
        const auto fileBytes = FileSystem::ReadBinary(path);
        if (!fileBytes) {
            GS_LOG_ERROR("glTF 导入: 读取文件失败 {}", path);
            return std::nullopt;
        }
        if (fileBytes->empty()) {
            GS_LOG_ERROR("glTF 导入: 文件为空 {}", path);
            return std::nullopt;
        }

        cgltf_options options{};
        options.file.read = &CustomFileRead;
        options.file.release = &CustomFileRelease;

        cgltf_data* data = nullptr;
        cgltf_result result =
            cgltf_parse(&options, fileBytes->data(), fileBytes->size(), &data);
        if (result != cgltf_result_success || data == nullptr) {
            GS_LOG_ERROR("glTF 导入: 解析失败 '{}' ({})", path, ResultName(result));
            if (data != nullptr) {
                cgltf_free(data);
            }
            return std::nullopt;
        }
        struct DataGuard {
            cgltf_data* ptr = nullptr;
            ~DataGuard() {
                if (ptr != nullptr) {
                    cgltf_free(ptr);
                }
            }
        } guard{data};

        // 外部 .bin / data URI 缓冲：gltf_path 传绝对路径，cgltf 内部拼相对目录。
        result = cgltf_load_buffers(&options, data, path.c_str());
        if (result != cgltf_result_success) {
            GS_LOG_ERROR("glTF 导入: 加载缓冲失败 '{}' ({})", path, ResultName(result));
            return std::nullopt;
        }

        ModelData model;
        std::unordered_map<const cgltf_material*, u32> materialMap;
        std::unordered_map<const cgltf_image*, Image> decodedImages;
        u32 defaultMaterialIndex = 0xFFFFFFFFu;

        const auto EnsureDefaultMaterial = [&]() -> u32 {
            if (defaultMaterialIndex == 0xFFFFFFFFu) {
                ModelMaterial material;
                material.name = "default";
                defaultMaterialIndex = static_cast<u32>(model.materials.size());
                model.materials.push_back(std::move(material));
            }
            return defaultMaterialIndex;
        };

        const auto DecodeImageForMaterial = [&](const cgltf_image* image,
                                                ModelMaterial& material) {
            if (image == nullptr) {
                return;
            }
            if (image->buffer_view != nullptr) {
                const cgltf_buffer_view* view = image->buffer_view;
                const cgltf_buffer* buffer = view->buffer;
                if (buffer == nullptr || buffer->data == nullptr ||
                    view->offset > buffer->size || view->size > buffer->size - view->offset) {
                    GS_LOG_WARN("glTF 导入: 内嵌贴图 bufferView 数据不可用，按无贴图处理");
                    return;
                }
                const auto* bytes =
                    static_cast<const u8*>(buffer->data) + static_cast<std::size_t>(view->offset);
                auto decoded = LoadImageFromMemory(bytes, static_cast<std::size_t>(view->size), 4,
                                                   std::string(path) + " (内嵌贴图)");
                if (decoded) {
                    material.embeddedTexture = std::move(*decoded);
                } else {
                    GS_LOG_WARN("glTF 导入: 内嵌贴图解码失败，按无贴图处理");
                }
                return;
            }
            const std::string uri = image->uri != nullptr ? std::string(image->uri) : std::string{};
            if (uri.empty()) {
                return;
            }
            if (uri.rfind("data:", 0) == 0) {
                const std::size_t comma = uri.find(',');
                if (comma == std::string::npos) {
                    GS_LOG_WARN("glTF 导入: data URI 贴图格式错误，按无贴图处理");
                    return;
                }
                const std::vector<u8> decodedBytes = DecodeBase64(std::string_view(uri).substr(comma + 1));
                if (decodedBytes.empty()) {
                    GS_LOG_WARN("glTF 导入: data URI 贴图解码为空，按无贴图处理");
                    return;
                }
                auto decoded = LoadImageFromMemory(decodedBytes.data(), decodedBytes.size(), 4,
                                                   std::string(path) + " (data URI 贴图)");
                if (decoded) {
                    material.embeddedTexture = std::move(*decoded);
                } else {
                    GS_LOG_WARN("glTF 导入: data URI 贴图解码失败，按无贴图处理");
                }
                return;
            }
            material.texturePath = model_util::ResolveTextureReference(
                path, assetsRoot, PercentDecode(uri));
        };

        const auto EnsureMaterial = [&](const cgltf_material* cgltfMaterial) -> u32 {
            if (cgltfMaterial == nullptr) {
                return EnsureDefaultMaterial();
            }
            if (const auto it = materialMap.find(cgltfMaterial); it != materialMap.end()) {
                return it->second;
            }
            ModelMaterial material;
            material.name = cgltfMaterial->name != nullptr ? cgltfMaterial->name : "material";
            const cgltf_float* factor = cgltfMaterial->pbr_metallic_roughness.base_color_factor;
            material.tint = glm::vec4{factor[0], factor[1], factor[2], factor[3]};

            const cgltf_texture_view& view =
                cgltfMaterial->pbr_metallic_roughness.base_color_texture;
            if (view.texture != nullptr && view.texcoord != 0) {
                GS_LOG_WARN("glTF 导入: 材质 '{}' 的 baseColorTexture 使用 TEXCOORD_{}；"
                            "MVP 只读取 TEXCOORD_0",
                            material.name, view.texcoord);
            }
            if (view.texture != nullptr) {
                DecodeImageForMaterial(view.texture->image, material);
            }
            const u32 index = static_cast<u32>(model.materials.size());
            model.materials.push_back(std::move(material));
            materialMap.emplace(cgltfMaterial, index);
            return index;
        };

        bool warnedSkippedPrimitive = false;
        bool warnedSkin = false;
        bool warnedOtherAttribute = false;
        glm::vec3 boundsMin{std::numeric_limits<float>::max()};
        glm::vec3 boundsMax{std::numeric_limits<float>::lowest()};
        bool anySubMesh = false;

        if (data->animations_count > 0) {
            GS_LOG_WARN("glTF 导入: '{}' 含 {} 段动画，MVP 不支持动画（按静态网格导入）", path,
                        static_cast<unsigned long long>(data->animations_count));
        }

        for (cgltf_size nodeIndex = 0; nodeIndex < data->nodes_count; ++nodeIndex) {
            const cgltf_node& node = data->nodes[nodeIndex];
            if (node.mesh == nullptr) {
                continue;
            }
            if (node.skin != nullptr && !warnedSkin) {
                warnedSkin = true;
                GS_LOG_WARN("glTF 导入: '{}' 含蒙皮节点，MVP 不支持骨骼（按绑定姿态静态网格导入）",
                            path);
            }

            cgltf_float worldFloats[16] = {0.0f};
            cgltf_node_transform_world(&node, worldFloats);
            const glm::mat4 localTransform = ToGlmMatrix(worldFloats);

            const cgltf_mesh& mesh = *node.mesh;
            for (cgltf_size primitiveIndex = 0; primitiveIndex < mesh.primitives_count;
                 ++primitiveIndex) {
                const cgltf_primitive& primitive = mesh.primitives[primitiveIndex];
                if (primitive.has_draco_mesh_compression) {
                    if (!warnedSkippedPrimitive) {
                        warnedSkippedPrimitive = true;
                        GS_LOG_WARN("glTF 导入: '{}' 含 Draco 压缩网格，MVP 不支持，已跳过", path);
                    }
                    continue;
                }
                const bool isTriangles = primitive.type == cgltf_primitive_type_triangles;
                const bool isStrip = primitive.type == cgltf_primitive_type_triangle_strip;
                const bool isFan = primitive.type == cgltf_primitive_type_triangle_fan;
                if (!isTriangles && !isStrip && !isFan) {
                    if (!warnedSkippedPrimitive) {
                        warnedSkippedPrimitive = true;
                        GS_LOG_WARN("glTF 导入: '{}' 含非三角形图元（点/线），已跳过", path);
                    }
                    continue;
                }

                const cgltf_accessor* positionAccessor =
                    FindAttribute(primitive, cgltf_attribute_type_position, 0);
                if (positionAccessor == nullptr || positionAccessor->count == 0) {
                    if (!warnedSkippedPrimitive) {
                        warnedSkippedPrimitive = true;
                        GS_LOG_WARN("glTF 导入: '{}' 有 primitive 缺少 POSITION，已跳过", path);
                    }
                    continue;
                }
                if (positionAccessor->count >= static_cast<cgltf_size>(0xFFFFFFFFu)) {
                    GS_LOG_ERROR("glTF 导入: '{}' 顶点数量超出 u32 上限", path);
                    return std::nullopt;
                }
                const cgltf_accessor* normalAccessor =
                    FindAttribute(primitive, cgltf_attribute_type_normal, 0);
                const cgltf_accessor* uvAccessor =
                    FindAttribute(primitive, cgltf_attribute_type_texcoord, 0);
                if (!warnedOtherAttribute) {
                    for (cgltf_size a = 0; a < primitive.attributes_count; ++a) {
                        const cgltf_attribute& attribute = primitive.attributes[a];
                        if ((attribute.type == cgltf_attribute_type_texcoord && attribute.index > 0) ||
                            attribute.type == cgltf_attribute_type_color ||
                            attribute.type == cgltf_attribute_type_tangent ||
                            attribute.type == cgltf_attribute_type_joints ||
                            attribute.type == cgltf_attribute_type_weights) {
                            warnedOtherAttribute = true;
                            GS_LOG_WARN("glTF 导入: '{}' 含额外顶点属性（TEXCOORD_1/COLOR/TANGENT/"
                                        "JOINTS/WEIGHTS），MVP 只取 POSITION/NORMAL/TEXCOORD_0",
                                        path);
                            break;
                        }
                    }
                }

                const cgltf_size vertexCount = positionAccessor->count;
                std::vector<MeshVertex> vertices(static_cast<std::size_t>(vertexCount));
                std::vector<u8> normalValid(static_cast<std::size_t>(vertexCount), 0);

                for (cgltf_size i = 0; i < vertexCount; ++i) {
                    MeshVertex& vertex = vertices[static_cast<std::size_t>(i)];
                    float p[3] = {0.0f, 0.0f, 0.0f};
                    if (!ReadAccessor(positionAccessor, i, p, 3)) {
                        GS_LOG_ERROR("glTF 导入: '{}' POSITION 读取失败（顶点 {}）", path,
                                     static_cast<unsigned long long>(i));
                        return std::nullopt;
                    }
                    vertex.position = glm::vec3{p[0], p[1], p[2]} * settings.scale;

                    if (normalAccessor != nullptr &&
                        settings.normals != ModelImportSettings::NormalMode::Calculate) {
                        float n[3] = {0.0f, 0.0f, 0.0f};
                        if (ReadAccessor(normalAccessor, i, n, 3)) {
                            const glm::vec3 normal{n[0], n[1], n[2]};
                            const float len = glm::length(normal);
                            if (len > 1.0e-8f) {
                                vertex.normal = normal / len;
                                normalValid[static_cast<std::size_t>(i)] = 1;
                            }
                        }
                    }

                    if (uvAccessor != nullptr) {
                        float uv[2] = {0.0f, 0.0f};
                        if (ReadAccessor(uvAccessor, i, uv, 2)) {
                            // glTF 与 GSEngine 的 UV 原点都在左上（v=0 为图像顶行），默认不翻转；
                            // settings.flipV 是额外翻转，用于修特殊资产。
                            vertex.uv = glm::vec2{uv[0], settings.flipV ? 1.0f - uv[1] : uv[1]};
                        }
                    } else {
                        vertex.uv = glm::vec2{0.0f, 0.0f};
                    }
                }

                // 索引列表（无索引时退化为顺序索引）。
                std::vector<u32> rawIndices;
                if (primitive.indices != nullptr) {
                    const cgltf_size indexCount = primitive.indices->count;
                    rawIndices.reserve(static_cast<std::size_t>(indexCount));
                    for (cgltf_size i = 0; i < indexCount; ++i) {
                        const cgltf_size index = cgltf_accessor_read_index(primitive.indices, i);
                        if (index >= vertexCount) {
                            GS_LOG_ERROR("glTF 导入: '{}' 索引 {} 越界（顶点数 {}）", path,
                                         static_cast<unsigned long long>(index),
                                         static_cast<unsigned long long>(vertexCount));
                            return std::nullopt;
                        }
                        rawIndices.push_back(static_cast<u32>(index));
                    }
                } else {
                    rawIndices.resize(static_cast<std::size_t>(vertexCount));
                    for (cgltf_size i = 0; i < vertexCount; ++i) {
                        rawIndices[static_cast<std::size_t>(i)] = static_cast<u32>(i);
                    }
                }

                // 三角带/三角扇 → 三角形列表。
                std::vector<u32> indices;
                if (isTriangles) {
                    if (rawIndices.size() % 3 != 0) {
                        GS_LOG_WARN("glTF 导入: '{}' 三角形索引数 {} 不是 3 的倍数，尾部已截断",
                                    path, rawIndices.size());
                    }
                    indices.assign(rawIndices.begin(),
                                   rawIndices.begin() +
                                       static_cast<std::ptrdiff_t>(rawIndices.size() / 3 * 3));
                } else if (isStrip) {
                    for (std::size_t i = 0; i + 2 < rawIndices.size(); ++i) {
                        if ((i & 1u) == 0) {
                            indices.push_back(rawIndices[i]);
                            indices.push_back(rawIndices[i + 1]);
                            indices.push_back(rawIndices[i + 2]);
                        } else {
                            indices.push_back(rawIndices[i + 1]);
                            indices.push_back(rawIndices[i]);
                            indices.push_back(rawIndices[i + 2]);
                        }
                    }
                } else {   // isFan
                    for (std::size_t i = 1; i + 1 < rawIndices.size(); ++i) {
                        indices.push_back(rawIndices[0]);
                        indices.push_back(rawIndices[i]);
                        indices.push_back(rawIndices[i + 1]);
                    }
                }
                if (indices.empty()) {
                    continue;
                }

                // 法线：Calculate 或缺失/零长（Auto）时按索引共享面积加权平均重新计算。
                const bool recompute = settings.normals != ModelImportSettings::NormalMode::None &&
                                       (settings.normals ==
                                            ModelImportSettings::NormalMode::Calculate ||
                                        std::find(normalValid.begin(), normalValid.end(), 0) !=
                                            normalValid.end());
                if (recompute) {
                    std::vector<glm::vec3> accum(static_cast<std::size_t>(vertexCount),
                                                 glm::vec3{0.0f});
                    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
                        const glm::vec3& p0 = vertices[indices[i]].position;
                        const glm::vec3& p1 = vertices[indices[i + 1]].position;
                        const glm::vec3& p2 = vertices[indices[i + 2]].position;
                        const glm::vec3 faceNormal = glm::cross(p1 - p0, p2 - p0);
                        accum[indices[i]] += faceNormal;
                        accum[indices[i + 1]] += faceNormal;
                        accum[indices[i + 2]] += faceNormal;
                    }
                    for (cgltf_size i = 0; i < vertexCount; ++i) {
                        const bool needs = settings.normals ==
                                               ModelImportSettings::NormalMode::Calculate ||
                                           normalValid[static_cast<std::size_t>(i)] == 0;
                        if (!needs) {
                            continue;
                        }
                        const glm::vec3& sum = accum[static_cast<std::size_t>(i)];
                        const float len = glm::length(sum);
                        vertices[static_cast<std::size_t>(i)].normal =
                            len > 1.0e-8f ? sum / len : glm::vec3{0.0f, 1.0f, 0.0f};
                    }
                } else if (settings.normals == ModelImportSettings::NormalMode::None) {
                    for (cgltf_size i = 0; i < vertexCount; ++i) {
                        if (normalValid[static_cast<std::size_t>(i)] == 0) {
                            vertices[static_cast<std::size_t>(i)].normal = glm::vec3{0.0f, 1.0f, 0.0f};
                        }
                    }
                }

                ModelSubMesh subMesh;
                subMesh.mesh.vertices = std::move(vertices);
                subMesh.mesh.indices = std::move(indices);
                subMesh.materialIndex = EnsureMaterial(primitive.material);
                subMesh.localTransform = localTransform;

                for (const MeshVertex& vertex : subMesh.mesh.vertices) {
                    const glm::vec4 world = localTransform * glm::vec4{vertex.position, 1.0f};
                    boundsMin = glm::min(boundsMin, glm::vec3{world});
                    boundsMax = glm::max(boundsMax, glm::vec3{world});
                }
                model.subMeshes.push_back(std::move(subMesh));
                anySubMesh = true;
            }
        }

        if (!anySubMesh) {
            GS_LOG_ERROR("glTF 导入: '{}' 未生成任何可绘制网格", path);
            return std::nullopt;
        }
        model.boundsMin = boundsMin;
        model.boundsMax = boundsMax;
        return model;
    }
};

} // namespace

std::unique_ptr<IModelLoader> CreateGltfModelLoader() {
    return std::make_unique<GltfModelLoader>();
}

} // namespace gs

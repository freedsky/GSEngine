#pragma once

#include <cstddef>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "render/LightSelection.h"
#include "render/Material.h"

namespace gs {

class Mesh;
class ITexture;

// ---- 3D 实例数据（M11）-------------------------------------------------------
// 每个实例 80 字节：mat4 model（64）+ vec4 tint（16）。
// 顶点着色器把它声明为实例化属性（location 4..7 = model 的 4 列，location 8 = tint；
// location 0..3 留给 Mesh 顶点 position/normal/uv/weights），
// 与 assets/shaders/{gl,vk}/mesh_instanced.vert 一一对应（GLM 列主序，按列上传）。
struct MeshInstance {
    glm::mat4 model{1.0f};
    glm::vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
};

inline constexpr u32 kMeshInstanceModelLocation = 4;   // 4,5,6,7 = model 的四列
inline constexpr u32 kMeshInstanceTintLocation = 8;
inline constexpr std::size_t kMeshInstanceBytes = sizeof(MeshInstance);

static_assert(sizeof(MeshInstance) == 80, "MeshInstance 必须保持 80 字节（4 个 float4 模型列 + tint）");

// 渲染器内部排队的一次 DrawMesh 提交（已解析好纹理，不持有资源）。
struct PendingMeshDraw {
    const Mesh* mesh = nullptr;
    const ITexture* texture = nullptr;   // 已解析（texture==nullptr 时是内置白纹理）
    glm::mat4 model{1.0f};
    glm::vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    Rect uv{0.0f, 0.0f, 1.0f, 1.0f}; // UV 子矩形（UI 文本逐字形）；场景网格默认整图
    u32 order = 0;                       // 实体创建序（保留给排序策略/调试）
    u64 sequence = 0;                    // 提交序（稳定排序 tie-breaker）
    bool receiveLight = true;            // M15.1.4：false = 无光照（不参与实例化合批）
    LightSelection selection{};          // M15.2：该物体选中的本地光下标（同一批必须一致）
    MaterialDesc material{};             // M15.4：逐 draw 管线状态 + alpha test（默认不透明）
};

// 一批同 (mesh, texture, selection) 的绘制（一个 GPU draw）。instances.size() == 1 时
// 渲染器走原逐物体管线；>= 2 走实例化管线。批键即"绘制状态签名"：
//   M11：mesh + texture（tint 进实例属性）；
//   M15.2：再并入选光集合 selection（材质系统落地前，它是 per-draw 状态差异的主要来源）。
struct MeshBatch {
    const Mesh* mesh = nullptr;
    const ITexture* texture = nullptr;
    LightSelection selection{};
    std::vector<MeshInstance> instances;
};

// 合批结果统计（供渲染器填充 Renderer3DStats，也可脱离 GPU 单测）。
struct BatchBuildResult {
    std::vector<MeshBatch> batches;
    std::size_t submitted = 0;           // 有效提交数（= 实例总数）
    std::size_t instancedBatches = 0;    // 走实例化管线的批次数（size >= 2）
    std::size_t instancedInstances = 0;  // 走实例化管线的实例总数
    std::size_t lightSplitBatches = 0;   // 仅因选光不同而多拆出的分组数（同 mesh/texture 的第 2+ 选光组）
};

// 实例缓冲的上传布局：所有可实例化批的实例数据拼成一整块，一次上传；
// firstInstanceByBatch 与 built.batches 下标一一对应，给出每批在 flat 中的起始实例下标
// （GL 用它偏移实例属性指针，VK 用它作 vkCmdDrawIndexed 的 firstInstance）。
// 这段是纯 CPU、后端无关的，放在公共层避免 GL / VK 两处重复计算导致漂移。
struct InstanceUploadPlan {
    std::vector<MeshInstance> instances;
    std::vector<u32> firstInstanceByBatch;
};

// 纯 CPU 的 3D 自动合批规划器（不依赖 GPU / 后端，可确定性单测）。
//
// 语义（M15.2，当前全部为不透明深度测试绘制）：
//   - 按 (mesh, texture, selection) 分组，组顺序 = 首次出现顺序，组内实例保持提交顺序；
//   - selection 不同（同 mesh/texture 但所选本地光不同）必须拆批，拆出的额外组数记入
//     BatchBuildResult::lightSplitBatches；
//   - 不透明绘制下重排不影响深度测试结果；将来的透明阶段需要"保序合批"，
//     由调用方按连续同键分段后再交给这里（策略不写死在这里）；
//   - 每组按 maxInstancesPerBatch 拆批（超限自动分块，与 2D 超单批自动冲批一致）；
//   - 单实例也作为一个 batch 返回（保持提交覆盖与统计口径）。
class MeshBatchBuilder {
public:
    static constexpr std::size_t kDefaultMaxInstancesPerBatch = 4096;

    [[nodiscard]] static BatchBuildResult Build(
        std::vector<PendingMeshDraw> draws,
        std::size_t maxInstancesPerBatch = kDefaultMaxInstancesPerBatch);

    // 由合批结果生成实例缓冲的扁平化上传布局（单实例批不进 flat，其偏移为 0）。
    [[nodiscard]] static InstanceUploadPlan BuildUploadPlan(const BatchBuildResult& built);
};

} // namespace gs

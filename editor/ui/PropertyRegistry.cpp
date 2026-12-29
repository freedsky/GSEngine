#include "editor/ui/PropertyRegistry.h"

#include <algorithm>
#include <cstdio>
#include <string>

#include "imgui.h"

#include "editor/ui/ImGuiBackend.h"
#include "editor/ui/GuiDrawers.h"
#include "editor/ui/LightingDrawers.h"
#include "editor/ui/PhysicsDrawers.h"
#include "editor/ui/Widgets.h"
#include "framework/Animator.h"
#include "framework/Camera.h"
#include "framework/Component.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/MeshRenderer.h"
#include "framework/Rotator.h"
#include "framework/Terrain/Terrain.h"
#include "render/Model.h"

namespace gs::editor {
namespace {

using gs::Animator;
using gs::BoxCollider;
using gs::Camera;
using gs::CameraTarget;
using gs::CellCoord;
using gs::MeshRenderer;
using gs::Rotator;
using gs::SpriteRenderer;
using gs::Terrain;

// ---- 内置组件绘制器 ----------------------------------------------------------
// 约定：
//   - 绘制器只面对具体类型；Disable 包裹由 PropertyRegistry::Draw 统一处理；
//   - 仅 mode == Edit 时把控件值写回组件（拖动中即写即预览，撤销由 Inspector 会话提交）；
//   - 每个可编辑控件画完立即 widgets::TrackEdit(ctx.edit)，让会话知道"手势结束了"；
//     只读态绘制的控件只做展示，不写回。

// 纹理路径编辑控件（SpriteRenderer / MeshRenderer 共用一处实现）：
// 本地编辑缓冲——回车或失焦才写回组件，逐字符写回会触发每次按键一次纹理回填 +
// 一串"加载失败"告警。缓冲状态由各组件抽屉各自持有（传入 state），不同组件/实体互不串扰。
struct TexturePathEditState {
    char buffer[256] = {};
    bool editing = false;
    EntityId entity{};
};

void DrawTexturePathWidget(TexturePathEditState& state, std::string& texturePath,
                           const gs::ITexture* texture, PropertyMode mode,
                           PropertyDrawContext& ctx, const char* unboundHint) {
    if (state.entity != ctx.entity) {
        state.entity = ctx.entity;
        state.editing = false; // 切换实体：丢弃上一条未提交的输入
    }
    if (!state.editing) {
        std::snprintf(state.buffer, sizeof(state.buffer), "%s", texturePath.c_str());
    }

    if (mode == PropertyMode::Edit) {
        ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 92.0f));
        const bool enter = ImGui::InputText("纹理", state.buffer, sizeof(state.buffer),
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        const bool active = ImGui::IsItemActive();
        const bool deactivatedAfterEdit = ImGui::IsItemDeactivatedAfterEdit();
        const bool deactivated = ImGui::IsItemDeactivated();
        if (enter || (deactivated && deactivatedAfterEdit)) {
            texturePath = state.buffer;
            state.editing = false;
        } else {
            state.editing = active;
        }
        widgets::TrackEdit(ctx.edit);

        ImGui::SameLine();
        const bool canPick = ctx.pickedAsset != nullptr && !ctx.pickedAsset->empty();
        ImGui::BeginDisabled(!canPick);
        const bool pickClicked = ImGui::Button("使用所选");
        ImGui::EndDisabled();
        if (pickClicked && canPick) {
            texturePath = *ctx.pickedAsset;
            std::snprintf(state.buffer, sizeof(state.buffer), "%s", texturePath.c_str());
            state.editing = false;
        }
        if (canPick && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("使用项目面板选中的资源：%s", ctx.pickedAsset->c_str());
        }
        widgets::TrackEdit(ctx.edit);
    } else {
        ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 92.0f));
        ImGui::InputText("纹理", state.buffer, sizeof(state.buffer),
                         ImGuiInputTextFlags_ReadOnly);
    }

    // 纹理缩略图 32×32（M4.3）：只在已绑定纹理时显示（不在绘制循环里反复调 LoadTexture，
    // 避免无效路径每帧刷 "加载失败" 日志；编辑提交后 Inspector 会立即 BindEntity 回填）。
    if (texture != nullptr) {
        ImGui::Image(ImGuiBackend::ToTexture(texture), ImVec2(32.0f, 32.0f));
        ImGui::SameLine();
    }
    widgets::HintText(texture != nullptr ? "运行时纹理: 已绑定" : unboundHint);
}

void DrawSpriteRenderer(SpriteRenderer& sprite, PropertyMode mode, PropertyDrawContext& ctx) {
    static TexturePathEditState s_TexturePathState;
    DrawTexturePathWidget(s_TexturePathState, sprite.texturePath, sprite.texture, mode, ctx,
                          "运行时纹理: 未绑定");

    float uv[4] = {sprite.uv.x, sprite.uv.y, sprite.uv.width, sprite.uv.height};
    if (widgets::DragFloat4Row("UV", uv, 0.01f, 0.0f, 1.0f, "%.3f") && mode == PropertyMode::Edit) {
        sprite.uv = gs::Rect{uv[0], uv[1], uv[2], uv[3]};
    }
    widgets::TrackEdit(ctx.edit);

    float size[2] = {sprite.size.x, sprite.size.y};
    if (widgets::DragFloat2Row("尺寸", size, 1.0f, 0.0f, 0.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        sprite.size = glm::vec2{size[0], size[1]};
    }
    widgets::TrackEdit(ctx.edit);

    int layer = sprite.layer;
    if (widgets::DragIntRow("层级", &layer, 1, 0, 255) && mode == PropertyMode::Edit) {
        sprite.layer = layer;
    }
    widgets::TrackEdit(ctx.edit);

    float color[4] = {sprite.color.r, sprite.color.g, sprite.color.b, sprite.color.a};
    if (ImGui::ColorEdit4("颜色", color) && mode == PropertyMode::Edit) {
        sprite.color = glm::vec4{color[0], color[1], color[2], color[3]};
    }
    widgets::TrackEdit(ctx.edit);
}

void DrawMeshRenderer(MeshRenderer& renderer, PropertyMode mode, PropertyDrawContext& ctx) {
    // 模型路径（M10）：与纹理路径同样的"本地缓冲 + 回车/失焦提交"编辑方式；
    // 提交后 Inspector 的 TrackEdit 会话会触发 NeedsRebind → SceneTextureBinder 回填模型。
    static TexturePathEditState s_ModelPathState;
    if (s_ModelPathState.entity != ctx.entity) {
        s_ModelPathState.entity = ctx.entity;
        s_ModelPathState.editing = false;
    }
    if (!s_ModelPathState.editing) {
        std::snprintf(s_ModelPathState.buffer, sizeof(s_ModelPathState.buffer), "%s",
                      renderer.modelPath.c_str());
    }
    if (mode == PropertyMode::Edit) {
        ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 92.0f));
        const bool enter = ImGui::InputText("模型", s_ModelPathState.buffer,
                                            sizeof(s_ModelPathState.buffer),
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        const bool active = ImGui::IsItemActive();
        const bool deactivatedAfterEdit = ImGui::IsItemDeactivatedAfterEdit();
        const bool deactivated = ImGui::IsItemDeactivated();
        if (enter || (deactivated && deactivatedAfterEdit)) {
            renderer.modelPath = s_ModelPathState.buffer;
            s_ModelPathState.editing = false;
        } else {
            s_ModelPathState.editing = active;
        }
        widgets::TrackEdit(ctx.edit);
        ImGui::SameLine();
        const bool canPick = ctx.pickedAsset != nullptr && !ctx.pickedAsset->empty();
        ImGui::BeginDisabled(!canPick);
        const bool pickClicked = ImGui::Button("使用所选##model");
        ImGui::EndDisabled();
        if (pickClicked && canPick) {
            renderer.modelPath = *ctx.pickedAsset;
            std::snprintf(s_ModelPathState.buffer, sizeof(s_ModelPathState.buffer), "%s",
                          renderer.modelPath.c_str());
            s_ModelPathState.editing = false;
        }
        widgets::TrackEdit(ctx.edit);
    } else {
        ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 92.0f));
        ImGui::InputText("模型", s_ModelPathState.buffer, sizeof(s_ModelPathState.buffer),
                         ImGuiInputTextFlags_ReadOnly);
    }
    if (!renderer.modelPath.empty()) {
        if (renderer.model != nullptr) {
            const std::string hint =
                "运行时模型: 已绑定（" + std::to_string(renderer.model->Parts().size()) +
                " 个子网格，模型路径优先于下方图元）";
            widgets::HintText(hint.c_str());
        } else {
            widgets::HintText("运行时模型: 未绑定（加载失败或尚未回填）");
        }
    }

    // 图元：字符串枚举 box / plane / terrain（未识别值由 FromJson 回落 box + 告警一次）。
    int primitiveIndex = 0;
    if (renderer.primitive == MeshRenderer::Primitive::Plane) {
        primitiveIndex = 1;
    } else if (renderer.primitive == MeshRenderer::Primitive::Terrain) {
        primitiveIndex = 2;
    }
    const char* primitiveItems[] = {"box（立方体）", "plane（平面）", "terrain（地形夹具）"};
    if (ImGui::Combo("图元", &primitiveIndex, primitiveItems, 3) && mode == PropertyMode::Edit) {
        if (primitiveIndex == 1) {
            renderer.primitive = MeshRenderer::Primitive::Plane;
        } else if (primitiveIndex == 2) {
            renderer.primitive = MeshRenderer::Primitive::Terrain;
        } else {
            renderer.primitive = MeshRenderer::Primitive::Box;
        }
    }
    widgets::TrackEdit(ctx.edit); // 提交时 NeedsRebind 会按新图元回填 mesh 指针

    // 尺寸：模型矩阵缩放（单位图元 Mesh 全局一份）。钳到 >= 0.01 与 Transform 缩放同理由：
    // 0/负尺寸会让模型矩阵退化。
    float size[3] = {renderer.size.x, renderer.size.y, renderer.size.z};
    if (widgets::DragFloat3Row("尺寸", size, 0.1f, 0.01f, 0.0f, "%.2f") &&
        mode == PropertyMode::Edit) {
        renderer.size = glm::vec3{size[0], size[1], size[2]};
    }
    widgets::TrackEdit(ctx.edit);

    // 纹理路径：与 SpriteRenderer 共用同一控件（各持一份编辑缓冲状态）。
    static TexturePathEditState s_TexturePathState;
    DrawTexturePathWidget(s_TexturePathState, renderer.texturePath, renderer.texture, mode, ctx,
                          "运行时纹理: 未绑定（按纯色 × 颜色显示）");
    widgets::HintText(renderer.mesh != nullptr ? "运行时网格: 已绑定（PrimitiveMeshCache）"
                                               : "运行时网格: 未绑定（模型实体或图形后端未就绪）");

    float color[4] = {renderer.color.r, renderer.color.g, renderer.color.b, renderer.color.a};
    if (ImGui::ColorEdit4("颜色", color) && mode == PropertyMode::Edit) {
        renderer.color = glm::vec4{color[0], color[1], color[2], color[3]};
    }
    widgets::TrackEdit(ctx.edit);

    bool receiveLight = renderer.receiveLight;
    if (ImGui::Checkbox("接收光照", &receiveLight) && mode == PropertyMode::Edit) {
        renderer.receiveLight = receiveLight;
    }
    widgets::TrackEdit(ctx.edit);
    widgets::HintText("关闭 = 自发光口径：直接输出贴图 × 颜色，跳过场景光照与雾");

    // M15.4：材质（轻量）——alpha test 遮罩与半透明。
    bool alphaTest = renderer.alphaTest;
    if (ImGui::Checkbox("Alpha 测试", &alphaTest) && mode == PropertyMode::Edit) {
        renderer.alphaTest = alphaTest;
    }
    widgets::TrackEdit(ctx.edit);
    if (renderer.alphaTest) {
        float cutoff = renderer.alphaCutoff;
        if (widgets::DragFloatRow("Alpha 阈值", &cutoff, 0.005f, 0.0f, 1.0f, "%.2f") &&
            mode == PropertyMode::Edit) {
            renderer.alphaCutoff = cutoff;
        }
        widgets::TrackEdit(ctx.edit);
        widgets::HintText("片元 alpha 低于阈值时 discard；走不透明深度写入，无半透明排序问题");
    }
    bool translucent = renderer.translucent;
    if (ImGui::Checkbox("半透明", &translucent) && mode == PropertyMode::Edit) {
        renderer.translucent = translucent;
    }
    widgets::TrackEdit(ctx.edit);
    if (renderer.translucent) {
        widgets::HintText("颜色 Alpha 作不透明度：按视深度远→近排序，深度只测不写");
    }

    widgets::HintText("尺寸经模型矩阵缩放；图元 Mesh 进程级共享，不随场景序列化");
}

// Camera 组件（M8.3）：投影模式 / 视场角 / 裁剪面 / 正交半高 / 优先级 / 清屏色。
// 相机位姿不在这里编辑——它就是实体的 Transform（本地 -Z 为朝向、+Y 为上），
// 与 Inspector 顶部的位置/旋转/缩放三行是同一份数据。
void DrawCamera(Camera& camera, PropertyMode mode, PropertyDrawContext& ctx) {
    int projectionIndex = camera.projection == Camera::Projection::Orthographic ? 1 : 0;
    const char* projectionItems[] = {"perspective（透视）", "orthographic（正交）"};
    if (ImGui::Combo("投影", &projectionIndex, projectionItems, 2) && mode == PropertyMode::Edit) {
        camera.projection = projectionIndex == 1 ? Camera::Projection::Orthographic
                                                 : Camera::Projection::Perspective;
    }
    widgets::TrackEdit(ctx.edit);

    // fovY：合法区间 (0, 180)，越界由 Camera3D::SetPerspective 钳制并告警一次。
    float fov = camera.fovY;
    if (widgets::DragFloatRow("视场角 fovY (°)", &fov, 0.5f, 1.0f, 179.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        camera.fovY = fov;
    }
    widgets::TrackEdit(ctx.edit);

    // 裁剪面：near > 0 且 far > near；非法值由 Camera3D::ApplyClipPlanes 统一钳制。
    float clip[2] = {camera.nearPlane, camera.farPlane};
    if (widgets::DragFloat2Row("裁剪面 near / far", clip, 0.1f, 0.01f, 0.0f, "%.2f") &&
        mode == PropertyMode::Edit) {
        camera.nearPlane = clip[0];
        camera.farPlane = clip[1];
    }
    widgets::TrackEdit(ctx.edit);

    float orthoSize = camera.orthoSize;
    if (widgets::DragFloatRow("正交半高 orthoSize", &orthoSize, 1.0f, 0.1f, 0.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        camera.orthoSize = orthoSize;
    }
    widgets::TrackEdit(ctx.edit);

    int priority = camera.priority;
    if (widgets::DragIntRow("优先级 priority", &priority, 1, -100, 100) &&
        mode == PropertyMode::Edit) {
        camera.priority = priority;
    }
    widgets::TrackEdit(ctx.edit);

    float color[4] = {camera.clearColor.r, camera.clearColor.g, camera.clearColor.b,
                      camera.clearColor.a};
    if (ImGui::ColorEdit4("清屏色", color) && mode == PropertyMode::Edit) {
        camera.clearColor = glm::vec4{color[0], color[1], color[2], color[3]};
    }
    widgets::TrackEdit(ctx.edit);

    widgets::HintText("朝向取实体 Transform：本地 -Z 为视线方向、+Y 为上");
    widgets::HintText("多台相机取 priority 最大者（并列取创建序靠前）；播放时 3D 视图使用");
}

void DrawBoxCollider(BoxCollider& box, PropertyMode mode, PropertyDrawContext& ctx) {
    float size[2] = {box.size.x, box.size.y};
    if (widgets::DragFloat2Row("尺寸", size, 1.0f, 0.0f, 0.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        box.size = glm::vec2{size[0], size[1]};
    }
    widgets::TrackEdit(ctx.edit);

    float offset[2] = {box.offset.x, box.offset.y};
    if (widgets::DragFloat2Row("偏移", offset, 1.0f, 0.0f, 0.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        box.offset = glm::vec2{offset[0], offset[1]};
    }
    widgets::TrackEdit(ctx.edit);

    bool isTrigger = box.isTrigger;
    if (ImGui::Checkbox("触发器", &isTrigger) && mode == PropertyMode::Edit) {
        box.isTrigger = isTrigger;
    }
    widgets::TrackEdit(ctx.edit);
}

void DrawCameraTarget(CameraTarget& target, PropertyMode mode, PropertyDrawContext& ctx) {
    float offset[2] = {target.offset.x, target.offset.y};
    if (widgets::DragFloat2Row("偏移", offset, 1.0f, 0.0f, 0.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        target.offset = glm::vec2{offset[0], offset[1]};
    }
    widgets::TrackEdit(ctx.edit);
}

void DrawAnimator(Animator& animator, PropertyMode mode, PropertyDrawContext& ctx) {
    (void)mode;
    (void)ctx;
    // 片段内容（帧列表/帧率/事件帧）由代码 AddClip 注册，不随场景序列化：
    // 这里只展示运行时状态，M3 不提供片段编辑。
    const std::string_view clip = animator.CurrentClipName();
    ImGui::Text("当前片段: %s", clip.empty() ? "（无）" : std::string{clip}.c_str());
    ImGui::Text("状态: %s | 帧 %d", animator.IsPlaying() ? "播放中" : "已停止",
                animator.CurrentFrame());
    widgets::HintText("动画片段内容由代码注册（AddClip），此处仅显示运行时状态");
}

void DrawRotator(Rotator& rotator, PropertyMode mode, PropertyDrawContext& ctx) {
    float speed = rotator.degreesPerSecond;
    if (widgets::DragFloatRow("角速度 (°/秒)", &speed, 1.0f, -3600.0f, 3600.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        rotator.degreesPerSecond = speed;
    }
    widgets::TrackEdit(ctx.edit);
    widgets::HintText("绕本地 Z 轴匀速旋转（正值 = 屏幕顺时针）；仅播放态由 Scene::Update 驱动");
    widgets::HintText("旋转写入 Transform 本地四元数；停止播放时由播放快照还原");
}

void DrawTerrain(Terrain& terrain, PropertyMode mode, PropertyDrawContext& ctx) {
    // 资产路径只读展示：换资产 = 换地形，走「删实体 + 新建」流程，避免编辑途中资产悬空。
    ImGui::Text("资产: %s", terrain.assetPath.empty() ? "（未设置）" : terrain.assetPath.c_str());
    ImGui::TextDisabled("覆盖 %d x %d tile（%.0f x %.0f 米）", terrain.TilesX(), terrain.TilesY(),
                        static_cast<double>(terrain.TilesX()) * 16.0,
                        static_cast<double>(terrain.TilesY()) * 16.0);

    // tile 矩形可中途修改：扩容由 TerrainSystem 即时补资产（填平 0），缩小即时移除多余瓦片。
    int minV[2] = {terrain.tileMin.x, terrain.tileMin.y};
    int maxV[2] = {terrain.tileMax.x, terrain.tileMax.y};
    bool changed = false;
    changed |= ImGui::InputInt2("范围最小格", minV);
    changed |= ImGui::InputInt2("范围最大格", maxV);
    if (changed && mode == PropertyMode::Edit) {
        // 与 TerrainDataAsset / Terrain::FromJson 同口径：单轴跨度最多 kTerrainMaxTilesPerAxis 个 tile。
        constexpr int kPadLimit = 4096;
        minV[0] = std::clamp(minV[0], -kPadLimit, kPadLimit);
        minV[1] = std::clamp(minV[1], -kPadLimit, kPadLimit);
        maxV[0] = std::clamp(maxV[0], -kPadLimit, kPadLimit);
        maxV[1] = std::clamp(maxV[1], -kPadLimit, kPadLimit);
        if (maxV[0] < minV[0]) {
            maxV[0] = minV[0];
        }
        if (maxV[1] < minV[1]) {
            maxV[1] = minV[1];
        }
        const int maxSpanX = std::min(kPadLimit, minV[0] + kTerrainMaxTilesPerAxis - 1);
        const int maxSpanY = std::min(kPadLimit, minV[1] + kTerrainMaxTilesPerAxis - 1);
        maxV[0] = std::min(maxV[0], maxSpanX);
        maxV[1] = std::min(maxV[1], maxSpanY);
        terrain.tileMin = CellCoord{minV[0], minV[1]};
        terrain.tileMax = CellCoord{maxV[0], maxV[1]};
    }
    if (changed) {
        widgets::TrackEdit(ctx.edit);
    }
    ImGui::TextDisabled("gridOffset (%d, %d)（拖 Transform 位置平移，吸附 16 m 网格）",
                        terrain.gridOffset.x, terrain.gridOffset.y);
    widgets::HintText("扩大范围：资产新增填平 0 的 tile，保存场景时写盘；缩小：立即移除多余瓦片（资产数据保留）");
}

} // namespace

PropertyRegistry& PropertyRegistry::Get() {
    static PropertyRegistry s_Instance;
    return s_Instance;
}

void PropertyRegistry::Register(std::string_view typeName, PropertyDrawFn fn) {
    m_Drawers[std::string{typeName}] = std::move(fn);
}

void PropertyRegistry::RegisterRemove(std::string_view typeName, RemoveComponentFn fn) {
    m_Removers[std::string{typeName}] = std::move(fn);
}

bool PropertyRegistry::RemoveComponent(gs::Entity& entity, std::string_view typeName) const {
    const auto it = m_Removers.find(std::string{typeName});
    if (it == m_Removers.end()) {
        return false;
    }
    it->second(entity);
    return true;
}

bool PropertyRegistry::HasRemover(std::string_view typeName) const {
    return m_Removers.find(std::string{typeName}) != m_Removers.end();
}

bool PropertyRegistry::Draw(gs::Component& component, PropertyMode mode,
                            PropertyDrawContext& drawContext) const {
    const auto it = m_Drawers.find(std::string{component.TypeName()});
    if (it == m_Drawers.end()) {
        return false;
    }
    // 只读态统一禁用：同一套绘制函数复用，不在每个字段上散落条件判断。
    if (mode == PropertyMode::ReadOnly) {
        ImGui::BeginDisabled();
    }
    it->second(component, mode, drawContext);
    if (mode == PropertyMode::ReadOnly) {
        ImGui::EndDisabled();
    }
    return true;
}

bool PropertyRegistry::Has(std::string_view typeName) const {
    return m_Drawers.find(std::string{typeName}) != m_Drawers.end();
}

void PropertyRegistry::RegisterBuiltinDrawers() {
    static const bool s_Done = [] {
        PropertyRegistry& registry = Get();
        // 类型名取自组件自己的 TypeName() 虚函数，避免与序列化注册表两份真相。
        const std::string spriteName{SpriteRenderer{}.TypeName()};
        const std::string meshName{MeshRenderer{}.TypeName()};
        const std::string boxName{BoxCollider{}.TypeName()};
        const std::string cameraName{CameraTarget{}.TypeName()};
        const std::string sceneCameraName{Camera{}.TypeName()};
        const std::string animatorName{Animator{}.TypeName()};
        const std::string rotatorName{Rotator{}.TypeName()};
        const std::string terrainName{Terrain{}.TypeName()};

        registry.RegisterDrawer<SpriteRenderer>(spriteName, &DrawSpriteRenderer);
        registry.RegisterDrawer<MeshRenderer>(meshName, &DrawMeshRenderer);
        registry.RegisterDrawer<BoxCollider>(boxName, &DrawBoxCollider);
        registry.RegisterDrawer<CameraTarget>(cameraName, &DrawCameraTarget);
        registry.RegisterDrawer<Camera>(sceneCameraName, &DrawCamera);
        registry.RegisterDrawer<Animator>(animatorName, &DrawAnimator);
        registry.RegisterDrawer<Rotator>(rotatorName, &DrawRotator);
        // Terrain 不注册移除桥：移除地形走「删除实体」流程（会同步清理 chunk/绑定）。
        registry.RegisterDrawer<Terrain>(terrainName, &DrawTerrain);

        // 类型擦除的移除桥（编辑器自备，不改 Entity.h）。
        registry.RegisterRemove<SpriteRenderer>(spriteName);
        registry.RegisterRemove<MeshRenderer>(meshName);
        registry.RegisterRemove<BoxCollider>(boxName);
        registry.RegisterRemove<CameraTarget>(cameraName);
        registry.RegisterRemove<Camera>(sceneCameraName);
        registry.RegisterRemove<Animator>(animatorName);
        registry.RegisterRemove<Rotator>(rotatorName);

        // 通用 UI 组件（UIRoot / UILayout / UIImage / UIText）：绘制器与移除桥在独立文件维护。
        RegisterGuiDrawers();
        // 物理组件（2D/3D 刚体/碰撞体/角色控制器/平台移动器）：M9.8 绘制器与移除桥。
        RegisterPhysicsDrawers();
        // 光照组件（Light / AmbientLight）：M15.0 绘制器与移除桥。
        RegisterLightingDrawers();
        return true;
    }();
    (void)s_Done;
}

} // namespace gs::editor

#include "editor/ui/HierarchyPanel.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "imgui.h"

#include "editor/core/EditorActions.h"
#include "editor/core/EditorContext.h"
#include "editor/ui/EditorLayout.h"
#include "framework/Scene.h"

namespace gs::editor {

// 每帧从 Scene 现取的树快照。
// Transform 没有反向 Entity 指针（设计如此），层级树只能靠这张表由 Transform* 找回实体；
// 实体数小（几百以内）每帧重建 O(n) 可忽略，上万时再改增量缓存。
// 绝不跨帧缓存 Entity*/Transform*：场景重载 / 延迟销毁会让它们整批失效。
struct TreeSnapshot {
    std::vector<gs::Entity*> roots;
    std::unordered_map<const gs::Transform*, std::vector<gs::Entity*>> children;
};

namespace {

void BuildSnapshot(gs::Scene& scene, TreeSnapshot& out) {
    out.roots.clear();
    out.children.clear();

    scene.ForEachEntity([&out](gs::Entity& entity) {
        // R2.4：世界/地形内部实体（cell 根、地形渲染 chunk）不进层级树。
        if (entity.tag == "world_cell" || entity.tag == "terrain_chunk" ||
            entity.tag == "world_terrain") {
            return;
        }
        const gs::Transform* parent = entity.transform.GetParent();
        if (parent == nullptr) {
            out.roots.push_back(&entity);
        } else {
            out.children[parent].push_back(&entity);
        }
    });

    // 按创建序（Entity::order）升序，tie-break 槽位 index：ForEachEntity 顺序不保证，
    // 固定顺序才能让树每帧不跳动。不能用 id.index 当主键——槽位 LIFO 复用，
    // 场景重载后 id.index 逆序，树会上下颠倒（M3.0 补丁）。
    const auto byOrder = [](const gs::Entity* a, const gs::Entity* b) {
        if (a->order != b->order) {
            return a->order < b->order;
        }
        return a->id.index < b->id.index;
    };
    std::sort(out.roots.begin(), out.roots.end(), byOrder);
    for (auto& [parent, list] : out.children) {
        (void)parent;
        std::sort(list.begin(), list.end(), byOrder);
    }
}

std::string EntityLabel(const gs::Entity& entity) {
    std::string label = entity.name.empty() ? std::string{"(未命名)"} : entity.name;
    if (!entity.tag.empty()) {
        label += std::format(" ({})", entity.tag);
    }
    return label;
}

struct CreateUIMenuItem {
    UIElementKind kind;
    const char* label;
    bool separatorBefore = false;
};

struct CreateMeshMenuItem {
    MeshEntityKind kind;
    const char* label;
};

constexpr CreateMeshMenuItem kCreateMeshMenuItems[] = {
    {MeshEntityKind::Box, "立方体（Cube）"},
    {MeshEntityKind::Plane, "平面（Plane）"},
};

constexpr CreateUIMenuItem kCreateUIMenuItems[] = {
    {UIElementKind::Canvas, "Canvas（Overlay）"},
    {UIElementKind::CanvasWorldSpace, "Canvas（World Space）"},
    {UIElementKind::Image, "Image（图片）"},
    {UIElementKind::Text, "Text（文本）"},
    {UIElementKind::Empty, "空 UI 节点"},
    {UIElementKind::Button, "Button（按钮）", true},
    {UIElementKind::Toggle, "Toggle（开关）"},
    {UIElementKind::ToggleGroup, "ToggleGroup（开关组）"},
    {UIElementKind::Slider, "Slider（滑条）"},
    {UIElementKind::StackLayout, "StackLayout（布局组）"},
    {UIElementKind::ScrollRect, "ScrollRect（滚动区）"},
};

// 工具箱按钮与右键「UI」子菜单共用的创建项列表；保持顺序与分隔线一致。
bool DrawCreateUIMenuItems(UIElementKind& picked) {
    bool selected = false;
    for (const CreateUIMenuItem& item : kCreateUIMenuItems) {
        if (item.separatorBefore) {
            ImGui::Separator();
        }
        if (ImGui::MenuItem(item.label)) {
            picked = item.kind;
            selected = true;
        }
    }
    return selected;
}

void QueueCreateUI(std::optional<UIElementKind>& pending, EntityId& pendingParent,
                   UIElementKind kind, EntityId parent) {
    pending = kind;
    pendingParent = parent;
}

// ---- M4.3 搜索过滤 / 拖拽改父辅助 -------------------------------------------

constexpr const char* kEntityDragPayload = "GS_EDITOR_ENTITY";

struct EntityDragPayload {
    unsigned int index = 0;
    unsigned int generation = 0;
};

bool ContainsIgnoreCase(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) {
        return true;
    }
    if (needle.size() > haystack.size()) {
        return false;
    }
    const auto lower = [](char c) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    };
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            if (lower(haystack[i + j]) != lower(needle[j])) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

// 递归收集"自身命中或任一后代命中"的实体（按 id.index 记）；返回子树是否有命中。
bool CollectVisible(gs::Entity& entity, const TreeSnapshot& snapshot, std::string_view filter,
                    std::unordered_set<unsigned int>& visible) {
    bool match = ContainsIgnoreCase(entity.name, filter);
    if (const auto it = snapshot.children.find(&entity.transform); it != snapshot.children.end()) {
        for (gs::Entity* child : it->second) {
            const bool childMatch = CollectVisible(*child, snapshot, filter, visible);
            match = match || childMatch;
        }
    }
    if (match) {
        visible.insert(entity.id.index);
    }
    return match;
}

} // namespace

// ---- 重命名 -----------------------------------------------------------------

void HierarchyPanel::BeginRename(const gs::Entity& entity) {
    m_Renaming = entity.id;
    m_RenameActiveEntity = entity.id;
    m_FocusRename = true;
    m_RenameActive = false;
    std::snprintf(m_RenameBuffer, sizeof(m_RenameBuffer), "%s", entity.name.c_str());
}

void HierarchyPanel::CommitRename(EditorContext& ctx, gs::Entity& entity) {
    const std::string newName = m_RenameBuffer;
    m_Renaming = EntityId{};
    m_RenameActiveEntity = EntityId{};
    m_RenameActive = false;
    m_FocusRename = false;
    if (newName != entity.name) {
        RenameEntity(ctx, entity.id, newName); // 动作层负责写回 + 入撤销栈
    }
}

void HierarchyPanel::CancelRename() {
    m_Renaming = EntityId{};
    m_RenameActiveEntity = EntityId{};
    m_RenameActive = false;
    m_FocusRename = false;
}

// ---- 树节点 -----------------------------------------------------------------

void HierarchyPanel::DrawEntityNode(EditorContext& ctx, const TreeSnapshot& snapshot,
                                    gs::Entity& entity, bool filterActive,
                                    const std::unordered_set<unsigned int>& visible) {
    const bool editable = ctx.IsEditable();

    // 行内重命名：用 InputText 顶替这一行（子树暂时收起，提交/取消后下一帧恢复）。
    if (m_Renaming == entity.id) {
        if (!editable) {
            CancelRename();
        } else {
            ImGui::PushID(static_cast<int>(entity.id.index));
            ImGui::Indent();
            ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 8.0f));
            if (m_FocusRename) {
                ImGui::SetKeyboardFocusHere();
                m_FocusRename = false;
            }
            const bool enter = ImGui::InputText(
                "##rename", m_RenameBuffer, sizeof(m_RenameBuffer),
                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            const bool active = ImGui::IsItemActive();
            const bool deactivated = ImGui::IsItemDeactivated();
            if (active) {
                m_RenameActive = true;
            }
            if (enter) {
                CommitRename(ctx, entity);
            } else if (deactivated && m_RenameActive) {
                if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                    CancelRename();
                } else {
                    CommitRename(ctx, entity);
                }
            }
            ImGui::Unindent();
            ImGui::PopID();
            return;
        }
    }

    ImGui::PushID(static_cast<int>(entity.id.index));

    const auto childIt = snapshot.children.find(&entity.transform);
    const bool hasChildren = (childIt != snapshot.children.end()) && !childIt->second.empty();
    bool hasVisibleChildren = hasChildren;
    if (filterActive && hasChildren) {
        hasVisibleChildren = false;
        for (gs::Entity* child : childIt->second) {
            if (visible.count(child->id.index) != 0) {
                hasVisibleChildren = true;
                break;
            }
        }
    }

    ImGuiTreeNodeFlags flags =
        ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
    if (ctx.selection.IsSelected(entity.id)) {
        flags |= ImGuiTreeNodeFlags_Selected;
    }
    if (filterActive) {
        flags |= ImGuiTreeNodeFlags_DefaultOpen; // 搜索时命中的分支自动展开
    }
    if (!hasVisibleChildren) {
        // 叶子：不画展开箭头，点击即选中（NoTreePushOnOpen 保证不用配 TreePop）。
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    }

    const bool dimmed = !entity.active;
    if (dimmed) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    }
    const std::string label = EntityLabel(entity);
    const bool open = ImGui::TreeNodeEx(label.c_str(), flags);
    if (dimmed) {
        ImGui::PopStyleColor();
    }

    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    if (clicked) {
        ctx.selection.Select(entity.id);
        // 双击进入行内重命名（记录意图，延后到遍历结束再开始，避免当帧改树节点结构）。
        if (editable && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            m_PendingRename = entity.id;
        }
    }

    // ---- M4.3 拖拽改父：源 = 本行实体，目标 = 另一实体行（成为其子）----
    if (editable) {
        if (ImGui::BeginDragDropSource()) {
            EntityDragPayload payload{entity.id.index, entity.id.generation};
            ImGui::SetDragDropPayload(kEntityDragPayload, &payload, sizeof(payload));
            ImGui::Text("移动 %s", entity.name.empty() ? "(未命名)" : entity.name.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* accepted = ImGui::AcceptDragDropPayload(kEntityDragPayload)) {
                if (accepted->Data != nullptr &&
                    accepted->DataSize == static_cast<int>(sizeof(EntityDragPayload))) {
                    EntityDragPayload payload{};
                    std::memcpy(&payload, accepted->Data, sizeof(payload));
                    m_PendingReparentChild = EntityId{payload.index, payload.generation};
                    m_PendingReparentParent = entity.id;
                }
            }
            ImGui::EndDragDropTarget();
        }
    }

    // 右键菜单：操作全部延后到遍历结束执行（删除/复制会改变实体集合）。
    if (ImGui::BeginPopupContextItem("##hierarchy_context")) {
        ImGui::TextDisabled("实体: %s", entity.name.empty() ? "(未命名)" : entity.name.c_str());
        ImGui::Separator();
        if (ImGui::MenuItem("重命名", nullptr, false, editable)) {
            m_PendingRename = entity.id;
        }
        if (ImGui::MenuItem("复制", nullptr, false, editable)) {
            m_PendingDuplicate = entity.id;
        }
        if (ImGui::MenuItem("删除", nullptr, false, editable)) {
            m_PendingDelete = entity.id;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("设为根", nullptr, false,
                            editable && entity.transform.GetParent() != nullptr)) {
            m_PendingDetach = entity.id;
        }
        if (ImGui::BeginMenu("UI", editable)) {
            UIElementKind kind = UIElementKind::Empty;
            if (DrawCreateUIMenuItems(kind)) {
                const bool isCanvas = (kind == UIElementKind::Canvas ||
                                       kind == UIElementKind::CanvasWorldSpace);
                QueueCreateUI(m_PendingCreateUI, m_PendingCreateUIParent, kind,
                              isCanvas ? EntityId{} : entity.id);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("2D 对象", editable)) {
            if (ImGui::MenuItem("静态物理矩形")) {
                m_PendingCreatePhysics2D = Physics2DEntityKind::StaticRectangle;
            }
            if (ImGui::MenuItem("掉落方块")) {
                m_PendingCreatePhysics2D = Physics2DEntityKind::FallingBox;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("3D 对象", editable)) {
            for (const CreateMeshMenuItem& item : kCreateMeshMenuItems) {
                if (ImGui::MenuItem(item.label)) {
                    m_PendingCreateMesh = item.kind;
                }
            }
            if (ImGui::MenuItem("相机（Camera）")) {
                m_PendingCreateCamera = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("掉落立方体")) {
                m_PendingCreatePhysics3D = Physics3DEntityKind::FallingCube;
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("地形（Terrain）…", nullptr, false, editable)) {
            m_PendingCreateTerrain = true;
        }
        ImGui::EndPopup();
    }

    if (hasVisibleChildren && open) {
        for (gs::Entity* child : childIt->second) {
            if (filterActive && visible.count(child->id.index) == 0) {
                continue;
            }
            DrawEntityNode(ctx, snapshot, *child, filterActive, visible);
        }
        ImGui::TreePop();
    }

    ImGui::PopID();
}

void HierarchyPanel::ProcessPendingActions(EditorContext& ctx) {
    if (m_PendingCreate != 0) {
        const int what = m_PendingCreate;
        m_PendingCreate = 0;
        if (ctx.IsEditable()) {
            if (what == 2) {
                CreateSpriteEntity(ctx);
            } else {
                CreateEmptyEntity(ctx);
            }
        }
    }
    if (m_PendingCreateMesh.has_value()) {
        const MeshEntityKind kind = *m_PendingCreateMesh;
        m_PendingCreateMesh.reset();
        if (ctx.IsEditable()) {
            CreateMeshEntity(ctx, kind);
        }
    }
    if (m_PendingCreateCamera) {
        m_PendingCreateCamera = false;
        if (ctx.IsEditable()) {
            CreateCameraEntity(ctx);
        }
    }
    if (m_PendingCreatePhysics2D.has_value()) {
        const Physics2DEntityKind kind = *m_PendingCreatePhysics2D;
        m_PendingCreatePhysics2D.reset();
        if (ctx.IsEditable()) {
            CreatePhysics2DEntity(ctx, kind);
        }
    }
    if (m_PendingCreatePhysics3D.has_value()) {
        const Physics3DEntityKind kind = *m_PendingCreatePhysics3D;
        m_PendingCreatePhysics3D.reset();
        if (ctx.IsEditable()) {
            CreatePhysics3DEntity(ctx, kind);
        }
    }
    if (m_PendingCreateTerrain) {
        m_PendingCreateTerrain = false;
        if (ctx.IsEditable()) {
            m_OpenCreateTerrain = true;
        }
    }
    if (m_PendingCreateUI.has_value()) {
        const UIElementKind kind = *m_PendingCreateUI;
        const EntityId parent = m_PendingCreateUIParent;
        m_PendingCreateUI.reset();
        m_PendingCreateUIParent = EntityId{};
        if (ctx.IsEditable()) {
            CreateUIElement(ctx, kind, parent);
        }
    }
    if (!m_PendingDuplicate.IsNull()) {
        const EntityId id = m_PendingDuplicate;
        m_PendingDuplicate = EntityId{};
        DuplicateEntity(ctx, id);
    }
    if (!m_PendingDetach.IsNull()) {
        const EntityId id = m_PendingDetach;
        m_PendingDetach = EntityId{};
        DetachEntityToRoot(ctx, id);
    }
    // 拖拽改父（M4.3）：父为空句柄 = 设为根；动作层负责保持世界位置、反成环与入撤销栈。
    if (!m_PendingReparentChild.IsNull()) {
        const EntityId child = m_PendingReparentChild;
        const EntityId parent = m_PendingReparentParent;
        m_PendingReparentChild = EntityId{};
        m_PendingReparentParent = EntityId{};
        ReparentEntity(ctx, child, parent);
    }
    if (!m_PendingDelete.IsNull()) {
        const EntityId id = m_PendingDelete;
        m_PendingDelete = EntityId{};
        DeleteEntity(ctx, id);
    }
    if (!m_PendingRename.IsNull()) {
        const EntityId id = m_PendingRename;
        m_PendingRename = EntityId{};
        if (gs::Entity* entity = ctx.scene->Find(id); entity != nullptr) {
            ctx.selection.Select(id);
            BeginRename(*entity);
        }
    }
}

void HierarchyPanel::Draw(EditorContext& ctx) {
    if (!ctx.showHierarchy) {
        return; // 面板隐藏（视图菜单/右上角关闭）：不提交窗口，停靠页随之隐藏
    }
    if (!ImGui::Begin(kHierarchyWindow, &ctx.showHierarchy, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }

    if (ctx.scene == nullptr) {
        ImGui::TextDisabled("没有打开的场景");
        ImGui::End();
        return;
    }

    gs::Scene& scene = *ctx.scene;
    const bool editable = ctx.IsEditable();

    // 正在重命名的实体被删/场景重载/进入播放 → 取消重命名。
    if (!m_Renaming.IsNull() &&
        (!editable || scene.Find(m_Renaming) == nullptr)) {
        CancelRename();
    }

    const std::string header =
        std::format("场景: {} | 实体 {}", scene.Name(), scene.EntityCount());
    ImGui::TextDisabled("%s", header.c_str());

    // 顶部操作栏（播放期间禁用）
    ImGui::BeginDisabled(!editable);
    if (ImGui::SmallButton("＋ 空实体")) {
        m_PendingCreate = 1;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("＋ 2D 对象")) {
        ImGui::OpenPopup("##hierarchy_create_2d");
    }
    if (ImGui::BeginPopup("##hierarchy_create_2d")) {
        if (ImGui::MenuItem("精灵（Sprite）")) {
            m_PendingCreate = 2;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("静态物理矩形")) {
            m_PendingCreatePhysics2D = Physics2DEntityKind::StaticRectangle;
        }
        if (ImGui::MenuItem("掉落方块")) {
            m_PendingCreatePhysics2D = Physics2DEntityKind::FallingBox;
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("＋ 3D 对象")) {
        ImGui::OpenPopup("##hierarchy_create_3d");
    }
    if (ImGui::BeginPopup("##hierarchy_create_3d")) {
        for (const CreateMeshMenuItem& item : kCreateMeshMenuItems) {
            if (ImGui::MenuItem(item.label)) {
                m_PendingCreateMesh = item.kind;
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("相机（Camera）")) {
            m_PendingCreateCamera = true;
        }
        if (ImGui::MenuItem("掉落立方体")) {
            m_PendingCreatePhysics3D = Physics3DEntityKind::FallingCube;
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("＋ 地形")) {
        m_OpenCreateTerrain = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("＋ UI")) {
        ImGui::OpenPopup("##hierarchy_create_ui");
    }
    if (ImGui::BeginPopup("##hierarchy_create_ui")) {
        UIElementKind kind = UIElementKind::Empty;
        if (DrawCreateUIMenuItems(kind)) {
            QueueCreateUI(m_PendingCreateUI, m_PendingCreateUIParent, kind, EntityId{});
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!ctx.selection.HasSelection());
    if (ImGui::SmallButton("复制")) {
        m_PendingDuplicate = ctx.selection.Primary();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("删除")) {
        m_PendingDelete = ctx.selection.Primary();
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    // 搜索过滤框（M4.3）：按名字子串过滤，命中的分支自动展开并保留祖先链。
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##hierarchy_search", "搜索实体名…", m_SearchBuffer,
                             sizeof(m_SearchBuffer));

    ImGui::Separator();

    TreeSnapshot snapshot;
    BuildSnapshot(scene, snapshot);
    const std::string filter = m_SearchBuffer;
    const bool filterActive = !filter.empty();
    std::unordered_set<unsigned int> visible;
    if (filterActive) {
        for (gs::Entity* root : snapshot.roots) {
            (void)CollectVisible(*root, snapshot, filter, visible);
        }
    }

    if (snapshot.roots.empty()) {
        ImGui::TextDisabled("（空场景）");
    } else if (filterActive) {
        bool any = false;
        for (gs::Entity* root : snapshot.roots) {
            if (visible.count(root->id.index) == 0) {
                continue;
            }
            any = true;
            DrawEntityNode(ctx, snapshot, *root, true, visible);
        }
        if (!any) {
            ImGui::TextDisabled("（没有匹配的实体）");
        }
    } else {
        for (gs::Entity* root : snapshot.roots) {
            DrawEntityNode(ctx, snapshot, *root, false, visible);
        }
    }

    // 空白区域：拖到此处成为根（M4.3）。
    if (editable) {
        const float width = std::max(60.0f, ImGui::GetContentRegionAvail().x);
        ImGui::InvisibleButton("##hierarchy_root_drop", ImVec2(width, 26.0f));
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* accepted = ImGui::AcceptDragDropPayload(kEntityDragPayload)) {
                if (accepted->Data != nullptr &&
                    accepted->DataSize == static_cast<int>(sizeof(EntityDragPayload))) {
                    EntityDragPayload payload{};
                    std::memcpy(&payload, accepted->Data, sizeof(payload));
                    m_PendingReparentChild = EntityId{payload.index, payload.generation};
                    m_PendingReparentParent = EntityId{}; // 根
                }
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::TextDisabled("拖拽实体到另一实体改父；拖到空白处成为根");
    }

    // 遍历结束：统一执行本帧收集到的操作意图（此时不再触碰 snapshot / 实体引用）。
    ProcessPendingActions(ctx);

    // R2.4：创建地形弹窗（宽/高 tile 数 + 初始高度；资产 + 实体 + Terrain 组件，并选中它）。
    if (m_OpenCreateTerrain) {
        m_OpenCreateTerrain = false;
        ImGui::OpenPopup("创建地形##create_terrain");
    }
    if (ImGui::BeginPopupModal("创建地形##create_terrain", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextDisabled("新建地形资产 assets/terrains/<名>/ 并创建 Terrain 组件实体");
        ImGui::SetNextItemWidth(220.0f);
        ImGui::InputText("名称（资产目录/实体名）", m_TerrainName, sizeof(m_TerrainName));
        ImGui::SliderInt("宽（tile 数）", &m_TerrainWidth, 1, 16);
        ImGui::SliderInt("高（tile 数）", &m_TerrainHeight, 1, 16);
        ImGui::DragFloat("初始高度 (m)", &m_TerrainFillHeight, 0.25f, -32.0f, 64.0f, "%.2f");
        ImGui::Spacing();
        if (ImGui::Button("创建", ImVec2(110.0f, 0.0f))) {
            const EntityId created =
                CreateTerrainEntity(ctx, m_TerrainName, m_TerrainWidth, m_TerrainHeight,
                                    m_TerrainFillHeight);
            if (!created.IsNull()) {
                ctx.showTerrain = true;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("取消", ImVec2(110.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        if (!ctx.statusError.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.42f, 1.0f), "%s", ctx.statusError.c_str());
        }
        ImGui::EndPopup();
    }

    ImGui::End();
}

} // namespace gs::editor

#pragma once

// ---- PhysicsSystem3D --------------------------------------------------------
// 3D 物理的 Scene 挂钩实体（M9.3 实装）：
//   PreStep  ：剔除失效绑定（实体没了/禁用/无 Collider3D）→ 发现新实体建体建形状 →
//              对账运行期改动的 Rigidbody3D/Collider3D（刚体属性变化重建物理体，
//              形状变化拆旧建新）→ 把外部改动过的 Transform 推回物理体；
//   Step     ：固定步累加器推进（fixedDt=1/60，maxSubSteps=5）；
//   PostStep ：取事件转成 Scene 事件队列（含接触点/法线/冲量）→
//              物理体位姿写回 Transform（保留父级局部换算）。
//
// 只持物理世界接口指针（非拥有），不 include 任何后端头，也不 include Scene。

#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "core/SlotMap.h"
#include "framework/physics/IPhysicsSystem.h"
#include "physics/CharacterBridge3D.h"
#include "physics/PhysicsSettings.h"
#include "physics/PhysicsTypes.h"

namespace gs {

class CharacterController3D;
class ICharacterBridge3D;
class IPhysicsWorld3D;
class Entity;
class Rigidbody3D;

class PhysicsSystem3D final : public IPhysicsSystem {
public:
    explicit PhysicsSystem3D(IPhysicsWorld3D* world = nullptr,
                             const PhysicsSettings3D& settings = PhysicsSettings3D{},
                             ICharacterBridge3D* characterBridge = nullptr) noexcept;
    ~PhysicsSystem3D() override;

    void PreStep(Scene& scene) override;
    void Step(float deltaSeconds) override;
    void PostStep(Scene& scene) override;

    [[nodiscard]] IPhysicsWorld3D* World() const noexcept { return m_World; }
    [[nodiscard]] usize BindingCount() const noexcept { return m_Bindings.size(); }
    [[nodiscard]] usize CharacterCount() const noexcept { return m_Characters.size(); }
    [[nodiscard]] glm::vec3 Gravity() const noexcept { return m_Settings.gravity; }
    bool SetGravity(const glm::vec3& gravity);
    // 实体 → 物理体对账表（physics.dump）：按实体槽序输出绑定/角色/未绑定行，供控制台与日志核对。
    [[nodiscard]] std::string DumpBindings(const Scene& scene) const;
    // 调试线框用的只读位姿查询（真实物理体位姿；未绑定/查询失败返回 false）
    [[nodiscard]] bool TryGetBodyPose(Handle entity, glm::vec3& outPosition,
                                      glm::quat& outRotation) const;
    [[nodiscard]] bool TryGetCharacterPose(Handle entity, glm::vec3& outCenter,
                                           glm::quat& outRotation) const;

private:
    struct BodyParams {
        BodyType type = BodyType::Static;
        float gravityScale = 1.0f;
        float linearDamping = 0.0f;
        float angularDamping = 0.0f;
        bool allowSleep = true;
    };

    struct ShapeBinding {
        ShapeId shape{};
        ShapeDesc3D desc; // mesh 指针字段置空；顶点/索引由下面两份 owned vector 持有
        std::vector<glm::vec3> meshVertices;
        std::vector<u32> meshIndices;
    };

    struct Binding {
        Handle entity{};
        BodyHandle body{};
        std::vector<ShapeBinding> shapes;
        BodyParams params;
        glm::vec3 worldPosition{0.0f, 0.0f, 0.0f};
        glm::quat worldRotation{1.0f, 0.0f, 0.0f, 0.0f};
    };

    struct CharacterBinding {
        Handle entity{};
        CharacterHandle3D handle{};
        CharacterController3D* controller = nullptr;
        std::string name;
        float radius = 0.0f;
        float height = 0.0f;
        float mass = 0.0f;
        float friction = 0.0f;
        float slopeLimit = 0.0f;
        bool enhancedSticking = false;
        u32 layer = 0xFFFFFFFFu;
        u32 mask = 0xFFFFFFFFu;
        glm::vec3 worldPosition{0.0f, 0.0f, 0.0f};
        glm::quat worldRotation{1.0f, 0.0f, 0.0f, 0.0f};
        // 动态平台搭载：上一步脚下命中的体
        bool trackValid = false;
        BodyHandle trackBody{};
        // 跳跃上升段：忽略贴地判定，避免起跳后立刻刷新 coyote 造成二段跳
        bool jumpAscent = false;
        bool hasSimulated = false;
        bool lastGrounded = false;
        // 本帧待消耗水平位移换算出的速度（m/s），帧首按实际固定步数折算一次
        glm::vec3 moveVelocity{0.0f, 0.0f, 0.0f};
    };

    static BodyParams MakeParams(const Rigidbody3D* rigidbody) noexcept;
    static bool SameParams(const BodyParams& a, const BodyParams& b) noexcept;
    static ShapeBinding MakeShapeBinding(ShapeId shape, const ShapeDesc3D& desc);
    static bool SameShapeBinding(const ShapeBinding& stored, const ShapeDesc3D& current) noexcept;
    static u64 RejectionSignature(BodyType bodyType, ShapeType3D shapeType) noexcept;

    void PruneBindings(Scene& scene);
    void DiscoverBindings(Scene& scene);
    void ReconcileBindings(Scene& scene);
    void SyncTransformsFromScene(Scene& scene);
    void WriteBackTransforms(Scene& scene);
    void ForwardEvents(Scene& scene);
    bool RejectShapeIfNeeded(const Entity& entity, const ShapeDesc3D& desc, BodyType bodyType,
                             u64 entityKey);

    void PruneCharacters(Scene& scene);
    void DiscoverCharacters(Scene& scene);
    void ReconcileCharacters(Scene& scene);
    void SyncCharacterTransformsFromScene(Scene& scene);
    void SimulateCharacters(float fixedDt);
    void SimulateCharacter(CharacterBinding& binding, CharacterController3D& controller,
                           float fixedDt);
    void PostSimulateCharacters(float fixedDt);
    void WriteBackCharacterTransforms(Scene& scene);
    void DestroyCharacterBody(CharacterBinding& binding, bool resetControllerState = true);
    [[nodiscard]] CharacterHandle3D CreateCharacter(const CharacterBinding& binding,
                                                    const glm::vec3& center,
                                                    const glm::quat& rotation,
                                                    const glm::vec3& velocity) const;
    [[nodiscard]] bool IsTrackedBodyValid(const CharacterBinding& binding) const;

    IPhysicsWorld3D* m_World = nullptr;
    PhysicsSettings3D m_Settings;
    float m_Accumulator = 0.0f;
    bool m_WarnedAccumulatorClamp = false;

    // key = PackHandle(entity)；m_BodyToEntity 的 value = PackHandle(entity)
    // （角色物理体事件句柄也登记于此，值同为实体的 PackHandle）
    std::unordered_map<u64, Binding> m_Bindings;
    std::unordered_map<u64, CharacterBinding> m_Characters;
    std::unordered_map<u64, u64> m_BodyToEntity;
    // 被拒绝实体（形状非法或与刚体类型不兼容）的 entityKey → 签名，避免每帧重复告警
    std::unordered_map<u64, u64> m_Rejected;
    // 角色建体拒绝告警去重（bit0 互斥、bit1 参数非法、bit2 建体失败/未绑定桥接）
    std::unordered_map<u64, u8> m_CharacterWarnings;
    // 非拥有指针：宿主保证桥接生命周期覆盖本系统（EditorContext: world → bridge → system）
    ICharacterBridge3D* m_CharacterBridge = nullptr;
};

} // namespace gs

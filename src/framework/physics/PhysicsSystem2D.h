#pragma once

// ---- PhysicsSystem2D --------------------------------------------------------
// 2D 物理的 Scene 挂钩实体（M9.1 实装，M9.2 扩展形状/参数对账）：
//   PreStep  ：剔除失效绑定（实体没了/禁用/无 Collider2D）→ 发现新实体建体建形状 →
//              对账运行期改动的 Rigidbody2D/Collider2D 参数（属性 setter / 重建形状）→
//              把外部改动过的 Transform 推回物理体；
//   Step     ：固定步累加器推进（fixedDt=1/60，maxSubSteps=5），无临时直通路径；
//   PostStep ：取事件转成 Scene 事件队列（含接触点/法线/冲量/穿透深度）→
//              物理体位姿写回 Transform（保留父级局部换算）。
//
// 只持物理世界接口指针（非拥有）：世界由宿主/工厂创建并管理生命周期；
// 本类不 include 任何后端头，也不 include Scene（仅前置声明，接口约定见 IPhysicsSystem.h）。
// 组件的 OnAttach/OnDetach 只记录意图，所有刚体/形状的创建与销毁都经由本系统队列统一处理。

#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "core/SlotMap.h"
#include "framework/physics/IPhysicsSystem.h"
#include "physics/PhysicsSettings.h"
#include "physics/PhysicsTypes.h"

namespace gs {

class CharacterController2D;
class IPhysicsWorld2D;
class Rigidbody2D;

class PhysicsSystem2D final : public IPhysicsSystem {
public:
    explicit PhysicsSystem2D(IPhysicsWorld2D* world = nullptr,
                             const PhysicsSettings2D& settings = PhysicsSettings2D{}) noexcept;
    ~PhysicsSystem2D() override;

    void PreStep(Scene& scene) override;
    void Step(float deltaSeconds) override;
    void PostStep(Scene& scene) override;

    [[nodiscard]] IPhysicsWorld2D* World() const noexcept { return m_World; }
    [[nodiscard]] usize BindingCount() const noexcept { return m_Bindings.size(); }
    [[nodiscard]] usize CharacterCount() const noexcept { return m_Characters.size(); }
    [[nodiscard]] glm::vec2 Gravity() const noexcept { return m_Settings.gravity; }
    bool SetGravity(const glm::vec2& gravity);
    // 实体 → 物理体对账表（physics.dump）：按实体槽序输出绑定/角色/未绑定行，供控制台与日志核对。
    [[nodiscard]] std::string DumpBindings(const Scene& scene) const;
    // 调试线框用的只读位姿查询（真实物理体位姿；未绑定/查询失败返回 false）
    [[nodiscard]] bool TryGetBodyPose(Handle entity, glm::vec2& outPosition,
                                      float& outRadians) const;
    [[nodiscard]] bool TryGetCharacterPose(Handle entity, glm::vec2& outCenter) const;

private:
    struct BodyParams {
        BodyType type = BodyType::Static;
        float gravityScale = 1.0f;
        float linearDamping = 0.0f;
        float angularDamping = 0.0f;
        bool fixedRotation = false;
        bool lockLinearX = false;
        bool lockLinearY = false;
        bool bullet = false;
        float mass = 0.0f;
    };

    struct ShapeBinding {
        ShapeId shape{};
        ShapeDesc2D desc;
    };

    struct Binding {
        Handle entity{};
        BodyHandle body{};
        std::vector<ShapeBinding> shapes;
        BodyParams params;
        glm::vec2 worldPosition{0.0f, 0.0f};
        float worldRadians = 0.0f;
    };

    struct CharacterBinding {
        Handle entity{};
        BodyHandle body{};
        CharacterController2D* controller = nullptr;
        std::string name;
        float radius = 0.0f;
        float height = 0.0f;
        u32 layer = 0xFFFFFFFFu;
        u32 mask = 0xFFFFFFFFu;
        glm::vec2 worldPosition{0.0f, 0.0f};
        // 动态平台搭载：上一步脚下命中的体及其上次采样位置
        bool trackValid = false;
        BodyHandle trackBody{};
        glm::vec2 trackPos{0.0f, 0.0f};
        // 跳跃上升段：忽略贴地判定，避免陡坡起跳后立刻刷新 coyote 造成二段跳
        bool jumpAscent = false;
        bool hasSimulated = false;
    };

    static BodyParams MakeParams(const Rigidbody2D* rigidbody) noexcept;
    static bool SameParams(const BodyParams& a, const BodyParams& b) noexcept;
    static bool SameShapeDesc(const ShapeDesc2D& a, const ShapeDesc2D& b) noexcept;
    static u64 RejectionSignature(const BodyParams& params,
                                  const std::vector<ShapeDesc2D>& shapes) noexcept;

    void PruneBindings(Scene& scene);
    void DiscoverBindings(Scene& scene);
    void ReconcileBindings(Scene& scene);
    void SyncTransformsFromScene(Scene& scene);
    void WriteBackTransforms(Scene& scene);
    void ForwardEvents(Scene& scene);

    // 角色探测只与实体碰撞体交互：跳过 trigger（传感器）命中，返回最近实体命中。
    [[nodiscard]] bool IsTriggerHit(const HitInfo2D& hit) const;
    [[nodiscard]] bool RaycastIgnoringTriggers(const Ray2D& ray, float maxDistance,
                                               u32 layerMask, HitInfo2D& out) const;
    [[nodiscard]] usize CountSolidOverlaps(const ShapeDesc2D& shape, const glm::vec2& position,
                                           float radians, u32 layerMask) const;

    void PruneCharacters(Scene& scene);
    void DiscoverCharacters(Scene& scene);
    void ReconcileCharacters(Scene& scene);
    void SyncCharacterTransformsFromScene(Scene& scene);
    void SimulateCharacters(float fixedDt);
    void SimulateCharacter(CharacterBinding& binding, CharacterController2D& controller,
                           float fixedDt);
    void WriteBackCharacterTransforms(Scene& scene);
    [[nodiscard]] BodyHandle CreateCharacterBody(const CharacterBinding& binding,
                                                 const glm::vec2& position,
                                                 const glm::vec2& velocity) const;
    void DestroyCharacterBody(CharacterBinding& binding, bool resetControllerState = true);

    IPhysicsWorld2D* m_World = nullptr;
    PhysicsSettings2D m_Settings;
    float m_Accumulator = 0.0f;
    bool m_WarnedAccumulatorClamp = false;

    // key = PackHandle(entity)；m_BodyToEntity 的 value = PackHandle(entity)
    std::unordered_map<u64, Binding> m_Bindings;
    std::unordered_map<u64, CharacterBinding> m_Characters;
    std::unordered_map<u64, u64> m_BodyToEntity;
    // 被拒绝实体（刚体/形状非法或后端拒绝）的 entityKey → 签名，避免每帧重复告警/重试
    std::unordered_map<u64, u64> m_Rejected;
    // 角色建体拒绝告警去重（bit0 互斥、bit1 参数非法、bit2 建体/加形状失败）
    std::unordered_map<u64, u8> m_CharacterWarnings;
};

} // namespace gs

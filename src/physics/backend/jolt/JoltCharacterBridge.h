#pragma once

// JoltCharacterBridge：ICharacterBridge3D 的 Jolt 实现。
// 实现体在 JoltWorld3D.cpp 内（与 JoltWorld3D::Impl 同 TU，沿用其全局初始化与编译选项），
// 本头不出现任何 JPH 类型。

#include <memory>

#include "physics/CharacterBridge3D.h"

namespace gs {

class JoltWorld3D;

class JoltCharacterBridge final : public ICharacterBridge3D {
public:
    explicit JoltCharacterBridge(JoltWorld3D& world);
    ~JoltCharacterBridge() override;

    JoltCharacterBridge(const JoltCharacterBridge&) = delete;
    JoltCharacterBridge& operator=(const JoltCharacterBridge&) = delete;

    [[nodiscard]] CharacterHandle3D CreateCharacter(const CharacterDesc3D& desc) override;
    void DestroyCharacter(CharacterHandle3D handle) override;
    [[nodiscard]] usize CharacterCount() const noexcept override;
    [[nodiscard]] BodyHandle CharacterEventBody(CharacterHandle3D handle) const override;

    void SetCharacterVelocity(CharacterHandle3D handle, const glm::vec3& velocity) override;
    void SetCharacterTransform(CharacterHandle3D handle, const glm::vec3& center,
                               const glm::quat& rotation) override;
    [[nodiscard]] bool GetCharacterState(CharacterHandle3D handle, glm::vec3& outCenter,
                                         glm::quat& outRotation,
                                         glm::vec3& outVelocity) const override;

    MoveResult3D PostSimulation(CharacterHandle3D handle, float fixedDt,
                                float maxSeparationDistance) override;
    [[nodiscard]] MoveResult3D GetLastResult(CharacterHandle3D handle) const override;

    [[nodiscard]] bool SweepCharacter(CharacterHandle3D handle, const glm::vec3& startCenter,
                                      const glm::quat& rotation, const glm::vec3& displacement,
                                      HitInfo3D& out) const override;
    usize OverlapCharacter(CharacterHandle3D handle, const glm::vec3& center,
                           const glm::quat& rotation, HitInfo3D* out,
                           usize capacity) const override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace gs

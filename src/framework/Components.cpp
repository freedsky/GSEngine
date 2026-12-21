#include "framework/Components.h"

#include "render/Texture.h"

namespace gs {

glm::vec2 SpriteRenderer::BaseSize() const noexcept {
    if (size.x > 0.0f && size.y > 0.0f) {
        return size;
    }
    if (texture != nullptr) {
        return glm::vec2{static_cast<float>(texture->Width()),
                         static_cast<float>(texture->Height())};
    }
    return glm::vec2{1.0f, 1.0f};
}

} // namespace gs

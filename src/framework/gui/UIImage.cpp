#include "framework/gui/UIImage.h"

#include <algorithm>

#include "framework/Components.h"
#include "framework/gui/GuiRender.h"
#include "render/Texture.h"

namespace gs::gui {
namespace {

struct SlicePiece {
    Rect dest;
    Rect uv;
};

} // namespace

void UIImage::Draw(GuiRenderContext& ctx, const Rect& rect) const {
    if (!ctx.HasRenderer() || rect.IsEmpty()) {
        return;
    }

    const glm::vec4 drawColor = color * ctx.tint;
    const auto usable = [](const ITexture* candidate) {
        return candidate != nullptr && candidate->IsValid() && candidate->Width() > 0 &&
               candidate->Height() > 0;
    };
    const ITexture* drawTexture = usable(texture) ? texture : nullptr;
    if (drawTexture == nullptr && usable(ctx.rootDefaultTexture)) {
        drawTexture = ctx.rootDefaultTexture;
    }
    if (drawTexture == nullptr) {
        // 缺纹理（且画布无默认主题纹理）：回退纯色块（与 SpriteRenderer 无纹理时的行为一致）。
        const u16 order = ctx.AllocateOrders(1);
        ctx.SubmitQuad(rect, Rect{0.0f, 0.0f, 1.0f, 1.0f}, nullptr, drawColor, order);
        return;
    }

    if (!sliced) {
        const u16 order = ctx.AllocateOrders(1);
        ctx.SubmitQuad(rect, Rect{0.0f, 0.0f, 1.0f, 1.0f}, drawTexture, drawColor, order);
        return;
    }

    const float texW = static_cast<float>(drawTexture->Width());
    const float texH = static_cast<float>(drawTexture->Height());
    float bl = std::max(0.0f, border.x);
    float bt = std::max(0.0f, border.y);
    float br = std::max(0.0f, border.z);
    float bb = std::max(0.0f, border.w);
    if (bl + br > texW && bl + br > 0.0f) {
        const float scale = texW / (bl + br);
        bl *= scale;
        br *= scale;
    }
    if (bt + bb > texH && bt + bb > 0.0f) {
        const float scale = texH / (bt + bb);
        bt *= scale;
        bb *= scale;
    }
    if (bl + br <= 0.0f || bt + bb <= 0.0f) {
        // 边框退化（例如全 0）：按普通整图绘制。
        const u16 order = ctx.AllocateOrders(1);
        ctx.SubmitQuad(rect, Rect{0.0f, 0.0f, 1.0f, 1.0f}, drawTexture, drawColor, order);
        return;
    }

    // 目标矩形比四个角还小时，按比例压缩角尺寸，避免中心区负宽。
    float dl = bl;
    float dr = br;
    float dt = bt;
    float db = bb;
    if (dl + dr > rect.width && dl + dr > 0.0f) {
        const float scale = rect.width / (dl + dr);
        dl *= scale;
        dr *= scale;
    }
    if (dt + db > rect.height && dt + db > 0.0f) {
        const float scale = rect.height / (dt + db);
        dt *= scale;
        db *= scale;
    }

    const float destX[4] = {rect.x, rect.x + dl, rect.Right() - dr, rect.Right()};
    const float destY[4] = {rect.y, rect.y + dt, rect.Bottom() - db, rect.Bottom()};
    const float srcX[4] = {0.0f, bl / texW, 1.0f - br / texW, 1.0f};
    const float srcY[4] = {0.0f, bt / texH, 1.0f - bb / texH, 1.0f};

    SlicePiece pieces[9];
    int count = 0;
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            const Rect dest{destX[col], destY[row], destX[col + 1] - destX[col],
                            destY[row + 1] - destY[row]};
            if (dest.width <= 0.0f || dest.height <= 0.0f) {
                continue;
            }
            const Rect uv{srcX[col], srcY[row], srcX[col + 1] - srcX[col],
                          srcY[row + 1] - srcY[row]};
            if (uv.width <= 0.0f || uv.height <= 0.0f) {
                continue;
            }
            pieces[count++] = SlicePiece{dest, uv};
        }
    }
    if (count == 0) {
        return;
    }

    const u16 baseOrder = ctx.AllocateOrders(static_cast<u16>(count));
    for (int i = 0; i < count; ++i) {
        ctx.SubmitQuad(pieces[i].dest, pieces[i].uv, drawTexture, drawColor,
                       static_cast<u16>(baseOrder + i));
    }
}

void UIImage::ToJson(nlohmann::json& out) const {
    UGraphic::ToJson(out);
    out["texture"] = texturePath;
    if (!textureRef.id.empty()) {
        out["asset"] = textureRef.id;
    }
    out["sliced"] = sliced;
    const float borderValues[4] = {border.x, border.y, border.z, border.w};
    component_detail::WriteFloats(out, "border", borderValues, 4);
}

bool UIImage::FromJson(const nlohmann::json& in) {
    if (!UGraphic::FromJson(in)) {
        return false;
    }
    component_detail::ReadString(in, "texture", texturePath);
    component_detail::ReadString(in, "asset", textureRef.id);
    component_detail::ReadBool(in, "sliced", sliced);
    float borderValues[4] = {border.x, border.y, border.z, border.w};
    if (component_detail::ReadFloats(in, "border", borderValues, 4)) {
        border = glm::vec4{borderValues[0], borderValues[1], borderValues[2], borderValues[3]};
    }
    return true;
}

} // namespace gs::gui

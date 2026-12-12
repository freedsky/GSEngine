#include "render/SpriteBatch.h"

#include <algorithm>
#include <cmath>

#include "core/Log.h"

namespace eva {
namespace {

// tint（0..1 的浮点）→ RGBA8 打包。
// 注意 !(v > 0) 而不是 (v < 0)：NaN 会走进第一个分支归零，
// 否则 NaN * 255 再转整数是未定义行为（x64 上通常得到一个巨大的数，颜色变白/花屏）。
u32 PackColorChannel(float v) {
    if (!(v > 0.0f)) {
        return 0u;
    }
    if (v > 1.0f) {
        return 255u;
    }
    return static_cast<u32>(v * 255.0f + 0.5f);
}

u32 PackColor(const glm::vec4& tint) {
    return PackColorChannel(tint.r) | (PackColorChannel(tint.g) << 8) |
           (PackColorChannel(tint.b) << 16) | (PackColorChannel(tint.a) << 24);
}

// 把 y 映射到 16 位无符号的可排序值。
// position.y 可以是负数（视口上方），直接转 u16 会变成 65535 而排到最后；
// 加 32768 偏移后，[0, 65535] 对应世界 y ∈ [-32768, 32767]，足够 2D 场景。
u32 PackSortY(float y) {
    const float biased = y + 32768.0f;
    if (!(biased > 0.0f)) {
        return 0u;   // 含 NaN
    }
    if (biased > 65535.0f) {
        return 65535u;
    }
    return static_cast<u32>(biased);
}

} // namespace

SpriteBatch::SpriteBatch() {
    // 顶点每帧重建，只预留容量（size 保持 0），这样 Vertices().size() 反映实际用量。
    m_Vertices.reserve(kMaxVertices);

    m_Entries.reserve(kMaxQuads);

    // 索引只与四边形序号有关，与精灵内容无关，所以一次生成、永不修改：
    //   第 i 个四边形 → 4i, 4i+1, 4i+2, 4i+2, 4i+3, 4i
    // 所有绘制命令共用这一份索引，靠"从第几个索引起画多少条"区分。
    m_Indices.resize(kMaxIndices);
    for (std::size_t quad = 0; quad < kMaxQuads; ++quad) {
        const u32 base = static_cast<u32>(quad * 4);
        u32* dst = m_Indices.data() + quad * 6;
        dst[0] = base + 0;
        dst[1] = base + 1;
        dst[2] = base + 2;
        dst[3] = base + 2;
        dst[4] = base + 3;
        dst[5] = base + 0;
    }
}

void SpriteBatch::Begin() {
    Clear();
}

void SpriteBatch::Clear() {
    m_Entries.clear();
    m_Vertices.clear();
    m_Commands.clear();
    m_TextureSlots.clear();
    m_Sequence = 0;
    m_Ended = false;
    // m_LoggedFull 故意不重置：容量不足是配置问题，一次提醒足够，
    // 每帧重报会把其它日志冲掉。
}

bool SpriteBatch::Submit(const Sprite& sprite) {
    if (m_Entries.size() >= kMaxQuads) {
        if (!m_LoggedFull) {
            EVA_LOG_ERROR("SpriteBatch 已满（{} 个四边形），后续精灵被丢弃；"
                          "应在 Renderer2D 层检测 Submit 返回值并提前 Flush",
                          kMaxQuads);
            m_LoggedFull = true;
        }
        return false;
    }

    // 键在这里算一次：End 只做排序，不再重复计算。
    Entry entry;
    entry.key = MakeSortKey(sprite);
    entry.sprite = sprite;
    m_Entries.push_back(entry);
    ++m_Sequence;
    m_Ended = false;   // 有新提交，之前展开的结果作废
    return true;
}

u8 SpriteBatch::TextureSlot(const ITexture* texture) {
    if (const auto it = m_TextureSlots.find(texture); it != m_TextureSlots.end()) {
        return it->second;
    }

    // 槽位只用于排序（不用于 GL 纹理单元），8 位宽度决定最多区分 256 张。
    // 超出部分统一落到 255：这些纹理在排序上无法区分，
    // 但 End() 分桶时用的是真实指针，所以仍然能正确切成多次 draw call。
    u8 slot = 255;
    if (m_TextureSlots.size() < 255) {
        slot = static_cast<u8>(m_TextureSlots.size());
    }
    m_TextureSlots.emplace(texture, slot);
    return slot;
}

u64 SpriteBatch::MakeSortKey(const Sprite& sprite) {
    const u64 layer = static_cast<u64>(sprite.layer) << 56;
    const u64 order = static_cast<u64>(sprite.order) << 40;
    // 纹理槽必须排在 y 之前。反过来（y 优先）会让"每个精灵 y 都不同"这一常态
    // 把同纹理的精灵全部打散，draw call 退化成"每个精灵一次"。
    // 代价：跨纹理的 y 顺序不再严格——需要严格 y 排序的场景请用同一图集，
    // 同一纹理内部的 y 顺序仍然是正确的。
    const u64 slot = static_cast<u64>(TextureSlot(sprite.texture)) << 32;
    const u64 y = static_cast<u64>(PackSortY(sprite.position.y)) << 16;
    const u64 sequence = static_cast<u64>(m_Sequence) & 0xFFFFu;
    return layer | order | slot | y | sequence;
}

void SpriteBatch::AppendQuad(const Sprite& sprite, u32 color) {
    const float halfW = sprite.size.x * 0.5f;
    const float halfH = sprite.size.y * 0.5f;

    // 以中心为原点的四个角，顺序：左上、右上、右下、左下（世界 y 向下）。
    glm::vec2 corners[4] = {
        {-halfW, -halfH},
        {halfW, -halfH},
        {halfW, halfH},
        {-halfW, halfH},
    };

    if (sprite.rotation != 0.0f) {
        const float c = std::cos(sprite.rotation);
        const float s = std::sin(sprite.rotation);
        for (glm::vec2& p : corners) {
            // 标准 2D 旋转矩阵。注意：世界坐标 y 向下，
            // 所以正角度在屏幕上看起来是**顺时针**（与 glm::rotate 一致）。
            p = {p.x * c - p.y * s, p.x * s + p.y * c};
        }
    }

    float u0 = sprite.uv.x;
    float v0 = sprite.uv.y;
    float u1 = sprite.uv.x + sprite.uv.width;
    float v1 = sprite.uv.y + sprite.uv.height;

    // 翻转只交换 UV 两端，不动顶点位置：
    // 这样绕序不变（将来开背面剔除不会被剔除），也不需要在外部传负的 size。
    if (sprite.flipX) {
        std::swap(u0, u1);
    }
    if (sprite.flipY) {
        std::swap(v0, v1);
    }

    const glm::vec2 topLeft = sprite.position + corners[0];
    const glm::vec2 topRight = sprite.position + corners[1];
    const glm::vec2 bottomRight = sprite.position + corners[2];
    const glm::vec2 bottomLeft = sprite.position + corners[3];

    m_Vertices.push_back({topLeft, {u0, v0}, color});
    m_Vertices.push_back({topRight, {u1, v0}, color});
    m_Vertices.push_back({bottomRight, {u1, v1}, color});
    m_Vertices.push_back({bottomLeft, {u0, v1}, color});
}

void SpriteBatch::End() {
    if (m_Ended) {
        return;   // 幂等：重复调用不再排序/展开
    }
    m_Ended = true;

    m_Vertices.clear();
    m_Commands.clear();
    if (m_Entries.empty()) {
        return;
    }

    // 排序键里已经包含提交序号，所以相同 key 不会出现（序列号唯一），
    // 用 std::sort 即可，不需要 stable_sort。
    std::sort(m_Entries.begin(), m_Entries.end(),
              [](const Entry& lhs, const Entry& rhs) { return lhs.key < rhs.key; });

    const ITexture* currentTexture = nullptr;
    for (const Entry& entry : m_Entries) {
        // 纹理变化 → 开新的绘制命令。因为排序把同纹理的精灵排到一起，
        // 这里天然得到"draw call 数 ≈ 可见纹理数"。
        if (m_Commands.empty() || entry.sprite.texture != currentTexture) {
            currentTexture = entry.sprite.texture;
            SpriteDrawCommand cmd;
            cmd.texture = currentTexture;
            cmd.firstQuad = m_Vertices.size() / 4;
            cmd.quadCount = 0;
            m_Commands.push_back(cmd);
        }
        m_Commands.back().quadCount += 1;
        AppendQuad(entry.sprite, PackColor(entry.sprite.tint));
    }
}

} // namespace eva

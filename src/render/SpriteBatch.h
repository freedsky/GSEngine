#pragma once

#include <cstddef>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "render/Sprite.h"

namespace gs {

class ITexture;

// 顶点布局与 assets/shaders/sprite.vert 的属性一一对应：
//   location 0: a_Position (vec2)
//   location 1: a_UV       (vec2)
//   location 2: a_Color    (4 × ubyte, normalized)
// 20 字节，和计划里的布局一致；下面的 static_assert 是给着色器的契约。
struct SpriteVertex {
    glm::vec2 position{0.0f, 0.0f};
    glm::vec2 uv{0.0f, 0.0f};
    u32 color = 0xFFFFFFFFu;   // RGBA8，字节序 R 在低位（小端下即 R,G,B,A）
};

static_assert(sizeof(SpriteVertex) == 20,
              "SpriteVertex 必须是 20 字节：着色器的 stride/offset 依赖它");

// 一次 draw call 的描述。顶点数据是整批共用的，
// 各次绘制只差"用哪个纹理"和"取哪一段索引"。
struct SpriteDrawCommand {
    const ITexture* texture = nullptr;
    std::size_t firstQuad = 0;    // 起始四边形序号（不是字节、不是顶点）
    std::size_t quadCount = 0;
};

// 精灵批处理器：把 N 个 Sprite 排好序、展开成顶点，再切成尽量少的 draw call。
//
// 零 GL 依赖：所有 GPU 操作都由 Flush 的回调在外部完成。
// 这既保证了分层（render 不碰 glad），也让它可以被 Tests.exe 直接单测——
// 顶点数、索引、排序结果、分桶数量都能在无窗口环境下断言。
//
// 使用流程：
//   batch.Begin();
//   for (sprite : sprites) batch.Submit(sprite);   // 满了返回 false
//   batch.End();                                    // 排序 + 展开顶点 + 切分命令
//   batch.Flush([&](const SpriteDrawCommand& cmd) { ... });   // 每段一个 draw call
class SpriteBatch {
public:
    // 16×1024 个四边形 = 65536 顶点、98304 索引，索引用 uint32。
    //
    // 为什么是 16384 而不是计划里写的 8192：M2 的验收标准是"1 万精灵 + 8 张纹理 ≤ 10 次 draw call"。
    // 单批只能装 8192 个，1 万精灵必然分两批，每批各 8 次 → 16 次，直接违背验收。
    // 16384 让 1 万精灵落在同一批里，代价是顶点缓冲约 1.3 MB（16k×4×20B），一次分配、长期复用。
    static constexpr std::size_t kMaxQuads = 16384;
    static constexpr std::size_t kMaxVertices = kMaxQuads * 4;
    static constexpr std::size_t kMaxIndices = kMaxQuads * 6;

    SpriteBatch();

    // 清空上一帧的提交并重置内部计数。
    // 顶点/索引的容量不释放——每帧复用同一块内存，避免反复分配。
    void Begin();

    // 提交一个精灵。
    // 返回 false 表示已满（kMaxQuads），该精灵被丢弃并记录一次错误。
    // 不在这里自动 Flush：提交阶段没有绘制回调，无法中断当前批次。
    bool Submit(const Sprite& sprite);

    // 排序 + 展开顶点 + 按 (纹理 | 容量) 切分成绘制命令。
    // 必须在 Begin 之后、Flush 之前调用；重复调用是幂等的。
    void End();

    // 逐条执行绘制命令，然后清空。
    // 回调签名：void(const SpriteDrawCommand&)
    // 调用方负责：上传 Vertices()、绑定 cmd.texture、按 cmd 的索引区间绘制。
    template <class F>
    void Flush(F&& drawCall) {
        for (const SpriteDrawCommand& cmd : m_Commands) {
            drawCall(cmd);
        }
        Clear();
    }

    // 只清空，不绘制（例如本帧没有任何可见精灵）。
    void Clear();

    [[nodiscard]] const std::vector<SpriteVertex>& Vertices() const noexcept {
        return m_Vertices;
    }
    [[nodiscard]] const std::vector<u32>& Indices() const noexcept {
        return m_Indices;
    }
    [[nodiscard]] const std::vector<SpriteDrawCommand>& Commands() const noexcept {
        return m_Commands;
    }

    // 已展开的四边形数量（= 顶点数 / 4）。
    [[nodiscard]] std::size_t QuadCount() const noexcept {
        return m_Vertices.size() / 4;
    }

    // 已提交、尚未展开的精灵数（End 之前 m_Vertices 为空，提交阶段判断"本批是否已满"
    // 要用这个：满了先由渲染器冲批，而不是让下一次 Submit 走满溢报错分支）。
    [[nodiscard]] std::size_t Count() const noexcept {
        return m_Entries.size();
    }

private:
    // 排序单元：键在 Submit 时一次算好，End 只做排序。
    // 把 key 和 sprite 放一起，排序时移动的就是连续内存，而不是"下标数组 + 随机访问"。
    struct Entry {
        u64 key = 0;
        Sprite sprite;
    };

    // 排序键：layer(8) | order(16) | textureSlot(8) | y(16) | sequence(16)
    //
    // 纹理槽必须排在 y **之前**：每个精灵的 y 几乎都不同，
    // 若 y 优先，同纹理的精灵会被 y 打散，draw call 退化成逐精灵绘制。
    // 代价是"跨纹理不保证 y 顺序"——需要严格 y 排序的场景请把角色放进同一图集，
    // 同一纹理内部的 y 顺序仍然正确。
    // 不是 noexcept：TextureSlot 会往哈希表里插入（可能分配内存）。
    [[nodiscard]] u64 MakeSortKey(const Sprite& sprite);

    // 把 texture 映射到 0..255 的槽位（只用于排序，不是 GL 纹理单元）。
    [[nodiscard]] u8 TextureSlot(const ITexture* texture);

    // 把 entry 展开成 4 顶点 + 6 索引。
    void AppendQuad(const Sprite& sprite, u32 color);

    std::vector<Entry> m_Entries;
    std::vector<SpriteVertex> m_Vertices;   // 容量 kMaxVertices，构造时分配
    std::vector<u32> m_Indices;             // 容量 kMaxIndices，构造时生成
    std::vector<SpriteDrawCommand> m_Commands;

    std::unordered_map<const ITexture*, u8> m_TextureSlots;
    u32 m_Sequence = 0;                     // 提交序号，保证排序稳定
    bool m_Ended = false;
    bool m_LoggedFull = false;              // 容量告警只打一次，避免刷屏
};

} // namespace gs

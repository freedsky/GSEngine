#pragma once

#include <glm/glm.hpp>

#include "core/Types.h"

namespace eva {

class ITexture;

// 一次"画一个四边形"的完整描述。纯数据，不含任何 GL 或逻辑。
//
// 生命周期约定（重要）：
//   Sprite 不持有纹理，只借一个指针。调用方必须保证纹理在
//   Submit 之后、SpriteBatch 被 Flush 之前一直有效。
//   实践中纹理由 ResourceManager 持有（M2.4），Sprite 只是临时请求，
//   这样一万个精灵不会产生一万次 shared_ptr 引用计数（原子操作，代价不低）。
//
// 坐标约定：
//   - position 是精灵**中心**的世界坐标（不是左上角）。
//     绕它旋转、以它为中心缩放，都不需要额外偏移；
//   - size 是**世界单位**（不是像素）——相机 zoom 由投影矩阵负责，
//     Sprite 这一层不认识屏幕分辨率；
//   - rotation 单位是**弧度**，逆时针为正（与 glm::rotate 一致）。
//
// Sprite 是平凡可拷贝的小结构（约 72 字节），
// 排序/搬移一万个实例的成本可以忽略——不要给它加虚函数或堆分配。
struct Sprite {
    const ITexture* texture = nullptr;

    glm::vec2 position{0.0f, 0.0f};   // 中心点（世界坐标）
    glm::vec2 size{1.0f, 1.0f};       // 宽高（世界单位）

    // 归一化的 UV 子矩形，取值 0..1。
    // 整张图就是 {0,0,1,1}；图集里的某一帧用 {x,y,w,h}（同样是 0..1）。
    // 注意这里不是像素坐标——转换成像素是加载图集时的事。
    Rect uv{0.0f, 0.0f, 1.0f, 1.0f};

    glm::vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};

    float rotation = 0.0f;            // 弧度，绕中心

    bool flipX = false;               // 水平翻转：交换 U 的两端
    bool flipY = false;               // 垂直翻转：交换 V 的两端

    // 排序：layer 决定大层级（背景 / 游戏 / UI），order 决定同层内的顺序。
    // 取值范围由排序键的位宽决定（layer 8 位、order 16 位），
    // 超出会被掩码截断，所以用固定宽度类型表达，而不是 int。
    u8 layer = 0;
    u16 order = 0;
};

} // namespace eva

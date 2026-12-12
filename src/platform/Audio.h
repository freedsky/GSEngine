#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "core/Types.h"

namespace eva {

// 采样格式。
//
// 只列这三种：U8/S16 是 WAV 素材的常见形式，F32 是设备原生格式。
// 故意不加 S24/S32 —— 素材里几乎见不到，SDL 内部也是以 S16 与 F32 为转换中枢的。
enum class SampleFormat : u8 {
    U8 = 0,
    S16 = 1,
    F32 = 2,
};

// PCM 格式描述。
struct AudioSpec {
    int sampleRate = 44100;
    int channels = 2;
    SampleFormat format = SampleFormat::S16;

    [[nodiscard]] bool IsValid() const noexcept {
        return sampleRate > 0 && channels > 0;
    }
};

// 解码后的一段音频：纯 CPU 数据，不含任何设备资源。
//
// 为什么保留**源格式**而不是加载时统一转成 float：
//   转换交给 SDL_AudioStream——重采样、声道数转换、整数/浮点互转它都处理，
//   而且重采样带低通滤波（粗暴丢采样会产生混叠噪声）。这套自己写不如让它做。
//
// 所有权：pcm 是值语义，谁持有 SoundData 谁保证它活着。
// 播放时设备会把需要的字节**拷进流队列**，所以 Play 返回后原数据就可以释放；
// 只有循环播放需要反复喂数据，那时设备内部会另存一份。
struct SoundData {
    AudioSpec spec;
    std::vector<u8> pcm;   // 与 spec 一致的原始交错字节
    float duration = 0.0f; // 秒，方便 UI 显示进度或做淡出计时

    [[nodiscard]] bool IsValid() const noexcept {
        return spec.IsValid() && !pcm.empty() && duration > 0.0f;
    }
};

// 一个正在播放的实例。0 是无效值（沿用"句柄 0 无效"的惯例）。
using SoundHandle = u32;

constexpr SoundHandle kInvalidSound = 0;

// 音量总线。最终音量 = master × bus × 单次播放音量。
//
// 分三级而不是只留一个总音量：设置界面要能单独拖 BGM 和音效，
// 而"用户把 BGM 调小"不该连带把音效也压小。
// 取值范围 0..1，超出会被钳制。
enum class AudioBus : u8 {
    Master = 0,
    Bgm = 1,
    Sfx = 2,
};

// 音频设备接口。上层只依赖它，不认识 SDL。
//
// 设备输出格式固定在内部（48kHz / 双声道 / F32），素材可以是任意格式，
// 由 SDL_AudioStream 在 Play 时转换。这样换素材不必迁就设备，
// 也不用为了改采样率把整套音效重导一遍。
class IAudioDevice {
public:
    virtual ~IAudioDevice() = default;

    IAudioDevice(const IAudioDevice&) = delete;
    IAudioDevice& operator=(const IAudioDevice&) = delete;

    // 必须显式写出默认构造函数：一旦声明了任何构造函数（包括 `= delete` 的拷贝构造），
    // 编译器就不再隐式生成默认构造函数。少了这一行，派生类 SDLAudioDevice 的
    // `= default` 构造函数会被连带删除，new 的时候报 C2280。
    IAudioDevice() = default;

    // 打开设备。失败返回 false（原因写日志）——调用方必须能接受"没有声音也能玩"，
    // 音频永远不该成为启动的硬依赖。
    virtual bool Init() = 0;

    // 关设备并回收全部实例。析构时也会做一次，但显式调用能控制顺序：
    // 必须在 SDL_Quit 之前，否则回调线程可能还在跑。
    virtual void Shutdown() = 0;

    // 读取并解码 WAV。
    // path 必须是**能直接打开**的路径：相对 assets 的路径请调用方先用
    // AssetPaths::PathOf 解析好再传进来（platform 层不认识 assets 层）。
    //
    // 只支持 WAV：FF1 风格素材用 22kHz 单声道，1 分钟约 2.6MB，体积可接受。
    // 需要 OGG 时再加 stb_vorbis，接口不用改（都是解出一段 PCM）。
    [[nodiscard]] virtual std::optional<SoundData> LoadWav(std::string_view path) = 0;

    // 开始播放，返回句柄；失败返回 kInvalidSound。
    // volume 是这一路的独立音量（0..1），与总线音量相乘。
    // loop 为 true 时设备内部保存一份 PCM 反复喂流。
    virtual SoundHandle Play(const SoundData& sound, AudioBus bus, float volume, bool loop) = 0;

    // 停止并回收。handle 无效或已经播完时**静默忽略**。
    // 不要在这里断言"句柄必须存在"：音效自然播完后,
    // 调用方再 Stop 一次是很常见的写法。
    virtual void Stop(SoundHandle handle) = 0;

    // 改一路正在播放的声音的单次音量（0..1）。句柄无效时静默忽略。
    //
    // 为什么需要它：BGM 交叉淡化只能靠"两路同时响、一路渐弱一路渐强"，
    // 而渐变意味着**播到一半还要改音量**。没有这个接口就只能把音量写死在
    // Play 那一刻，淡化只能用"停掉再播"假装，会听出断口。
    // 实现上直接改流上的增益，不会重新入队数据、也不会打断播放。
    virtual void SetVolume(SoundHandle handle, float volume) = 0;

    // 该句柄是否还在播。已播完并被自动回收的返回 false。
    //
    // 音效池靠它判断槽位能不能复用。比"按 duration 估算"准确：
    // 设备什么时候真正放完只有设备自己知道（还牵涉缓冲区里的余量）。
    [[nodiscard]] virtual bool IsPlaying(SoundHandle handle) const = 0;

    // 停掉所有实例（切场景、暂停时用）。
    virtual void StopAll() = 0;

    virtual void SetBusVolume(AudioBus bus, float volume) = 0;
    [[nodiscard]] virtual float BusVolume(AudioBus bus) const = 0;

    // 每帧调用：回收已经放完的实例。
    //
    // 判断依据是"流队列里的数据被设备取空了"，**不是**"时长到了"。
    // 这条区别就是爆音的根源：队列里还剩数据就销毁流，剩下的波形被硬截断，
    // 若最后一个采样点的幅度不是 0，信号就出现一个阶跃——扬声器听到的是"咔哒"。
    // 多个音效同时结束时尤其明显：几段波形在同一时刻被切断，阶跃叠加成一次爆音。
    virtual void Update() = 0;

    [[nodiscard]] virtual std::size_t ActiveSoundCount() const = 0;

    // 设备是否可用。为 false 时所有播放调用都是空操作。
    [[nodiscard]] virtual bool IsValid() const = 0;
};

// 创建设备（不打开）。Init 之前 IsValid 为 false。
[[nodiscard]] std::unique_ptr<IAudioDevice> CreateAudioDevice();

} // namespace eva

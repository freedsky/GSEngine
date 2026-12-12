#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

#include "platform/Audio.h"

// 前向声明 SDL 类型，避免在头文件里 include <SDL3/SDL.h>。
// 成员里只出现指针，编译器不需要知道结构体大小。
struct SDL_AudioStream;

namespace eva {

// IAudioDevice 的 SDL3 实现。
// 这是全仓库仅有的允许 include <SDL3/SDL.h> 的位置之一（platform/backend）。
//
// ---- 混音在哪做 ----
// 一个设备 + 每路声音一个自己的 SDL_AudioStream，全部 SDL_BindAudioStream 绑到
// 同一个设备上。SDL 文档写得很明确："data for all bound streams will be mixed
// together and fed to the device"——所以**混音由 SDL 在音频线程里完成**。
//
// 为什么不"把 8 路 PCM 都 Put 到同一个流里"：一个流是**串行**的字节队列，
// 后 Put 的数据排在前面数据之后，出来是首尾相接（这一路播完才响下一路），
// 不是叠加。要在一个流里混音就必须自己按采样相加，而且得在音频线程回调里做，
// 否则主线程一卡顿（加载贴图、编译着色器）声音就断续。
//
// 为什么不自己写 mixer：多路相加会超出 [-1, 1] 需要削波或限幅，
// 叠加时的音量平衡、以及 22kHz→48kHz 重采样带低通滤波，全都是 SDL 已经做好的。
// 自己写一遍只会用 bug 换到同样的功能。
class SDLAudioDevice final : public IAudioDevice {
public:
    SDLAudioDevice() = default;
    ~SDLAudioDevice() override; // 内部调用 Shutdown，保证析构也能收干净

    SDLAudioDevice(const SDLAudioDevice&) = delete;
    SDLAudioDevice& operator=(const SDLAudioDevice&) = delete;

    // ---- IAudioDevice ----
    bool Init() override;
    void Shutdown() override;

    [[nodiscard]] std::optional<SoundData> LoadWav(std::string_view path) override;

    SoundHandle Play(const SoundData& sound, AudioBus bus, float volume, bool loop) override;
    void Stop(SoundHandle handle) override;
    void SetVolume(SoundHandle handle, float volume) override;
    [[nodiscard]] bool IsPlaying(SoundHandle handle) const override;
    void StopAll() override;

    void SetBusVolume(AudioBus bus, float volume) override;
    [[nodiscard]] float BusVolume(AudioBus bus) const override;

    void Update() override;

    [[nodiscard]] std::size_t ActiveSoundCount() const override { return m_Voices.size(); }
    [[nodiscard]] bool IsValid() const override { return m_Device != 0; }

    // 把字节数向下对齐到「源格式一帧」的整数倍。
    //
    // SDL_PutAudioStreamData 只接受整帧长度：多出半个采样帧时它不是截断、
    // 也不是补齐，而是**整段拒收**并报 "Can't add partial sample frames"。
    // 11025Hz 单声道 16bit 的半秒是 11025 字节 = 5512.5 帧，于是每一首
    // 11025Hz 的 BGM 都写不进去 —— M6.10 实机"音效正常、BGM 全哑"就是这个。
    //
    // 放在 public 且是纯函数，是为了让单测能直接覆盖它：SDLAudioDevice
    // 在测试环境里打不开设备，而这段取整逻辑恰恰是最容易写错的地方。
    [[nodiscard]] static constexpr int AlignDownToFrame(int bytes, int frameBytes) noexcept {
        if (frameBytes <= 0 || bytes <= 0) {
            return 0;
        }
        return bytes - (bytes % frameBytes);
    }

private:
    // 一路上正在播放的声音。
    //
    // 每个 Voice 独占一个 SDL_AudioStream：创建时 src 是素材格式、dst 是设备格式，
    // 转换与重采样在 SDL 内部完成，所以 22kHz 单声道的老素材不用预先重导。
    struct Voice {
        SoundHandle handle = kInvalidSound; // 对外句柄，用于 Stop
        SDL_AudioStream* stream = nullptr;  // 已绑定到设备的流
        AudioBus bus = AudioBus::Sfx;
        float volume = 1.0f;  // 单次播放音量（不与总线相乘，此处存原值）
        bool loop = false;

        // 仅循环播放时非空：队列快被取空时要再喂一遍。
        // 非循环的 Voice 把数据 Put 进去就不再需要原 PCM 了——流内部有副本，
        // 所以这里留空，避免 SoundData 的所有权被拽进 platform 层。
        std::vector<u8> pcm;

        // 循环时下一次要从 pcm 的哪个字节开始喂。
        // 没有它就只能每次从开头重喂一份完整拷贝，要么循环接缝处重复一小段，
        // 要么（阈值大于一份长度时）队列无限堆积。
        std::size_t loopOffset = 0;

        int bytesPerSecond = 0; // 源格式每秒字节数，算补料阈值用

        // 源格式单帧字节数（一帧 = 所有声道一次采样）。
        // 回收判定用：SDL 转换器会残留尾差（详见 Update 里的说明），
        // "队列只剩不到若干个源帧"就是播完了。
        int srcFrameBytes = 0;
    };

    // 设备输出格式在内部固定。素材可以是任意格式，Play 时由 SDL 转换。
    // 48kHz 是绝大多数声卡的原生采样率，能省掉一层重采样；
    // F32 是 SDL 内部的转换中枢，多路相加时不丢精度。
    static constexpr int kDeviceSampleRate = 48000;
    static constexpr int kDeviceChannels = 2;

    // 循环播放的"缓冲目标"：队列里的数据低于这么多秒，就把差额补齐。
    //
    // 不能太小：Update 每帧才调一次（60Hz 约 16ms 一帧），
    // 若目标只有几十毫秒，一次掉帧（加载、切场景）就能把队列跑空 → 循环接缝处断音。
    // 也不能太大：改动会延后生效，而且白白多吃内存。
    // 0.5 秒足够扛住十几帧的卡顿。
    //
    // 关键：补的是**差额**而不是"再喂一份"。见 RefillLoop 的说明。
    static constexpr float kLoopRefillSeconds = 0.5f;

    static constexpr std::size_t kBusCount = 3; // Master / Bgm / Sfx

    [[nodiscard]] static constexpr std::size_t BusIndex(AudioBus bus) noexcept {
        return static_cast<std::size_t>(bus);
    }

    // 总线是枚举，理论上不会越界，但 Play 的 bus 来自调用方，
    // 一旦传了个没定义的整数，越界写 m_BusVolume 就是内存破坏。
    // 挡住它比信任调用方便宜。
    [[nodiscard]] static constexpr bool IsValidBus(AudioBus bus) noexcept {
        return BusIndex(bus) < kBusCount;
    }

    // FindIndex 的"没找到"返回值。用 npos 而不是 -1：
    // 下标是 std::size_t，负数会被隐式转成一个巨大的正数，比较时容易写错。
    static constexpr std::size_t kNoVoice = static_cast<std::size_t>(-1);

    // 找 Voice 下标。句柄无效或已经回收时返回 kNoVoice——Stop 据此静默返回。
    [[nodiscard]] std::size_t FindIndex(SoundHandle handle) const noexcept;

    // 最终音量 = master × bus × 单次音量，钳制到 0..1。
    // 用 SDL_SetAudioStreamGain 而不是自己乘到采样上：
    // 这样调音量不必重新 Put 数据，也不会因为量化在低音量时产生失真。
    [[nodiscard]] float EffectiveGain(const Voice& voice) const noexcept;
    void ApplyGain(Voice& voice) noexcept;

    // 顺序是先解绑、再销毁。反过来做不到：流销毁后就没有对象可解绑了，
    // 设备手上留着悬空指针。SDL 其实会在销毁时自动解绑，但依赖内部行为
    // 不如自己写清楚——而且这几行的代价是零。
    void DestroyVoice(std::size_t index) noexcept;

    // 循环播放补料：把队列补到 kLoopRefillSeconds 对应的字节数。
    // 不标 noexcept：失败时要写日志，而日志的格式化会分配内存。
    void RefillLoop(Voice& voice);

    // 补料目标字节数 = kLoopRefillSeconds × 每秒字节数。
    //
    // 注意这是"补到多少"，不是"低于多少就补一份"：
    // 后者在循环比阈值短时会出问题——补一份后仍然低于阈值，下一帧再补，
    // 0.1 秒的循环会以每秒 6 倍的速度堆数据，队列无限增长。
    [[nodiscard]] int RefillTargetBytes(const Voice& voice) const noexcept;

    // SDL_AudioDeviceID 是 Uint32 的 typedef，没法前向声明，
    // 所以用 u32 存（0 = 未打开），.cpp 里再转回 SDL 的类型。
    u32 m_Device = 0;

    // 下标即 AudioBus 的枚举值。Play / SetBusVolume 都先用 IsValidBus 挡一道。
    std::array<float, kBusCount> m_BusVolume{1.0f, 1.0f, 1.0f};

    // 活跃声音列表。数量是"同时发声的音效数"，个位数，线性查找比哈希表更快，
    // 而且不需要为每个音效分配节点。
    std::vector<Voice> m_Voices;

    // 句柄单调递增，0 保留给"无效"。绕回 0 时跳回 1（理论上不可能，但不留隐患）。
    u32 m_NextHandle = 1;
};

} // namespace eva

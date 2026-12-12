#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "core/Types.h"
#include "platform/Audio.h"

namespace eva {

// 音频门面：把游戏侧的"按名字播音效 / 播 BGM"翻译成设备层的句柄操作。
//
// 为什么要在 IAudioDevice 之上再包一层：
//   设备层只认 `SoundData` 和句柄，它不知道 `"hit"` 是什么，也不知道
//   "BGM 只有一路、音效最多 8 路"。这些是**策略**，属于这里；
//   设备只负责**机制**（开流、混音、回收）。
//
// 本层负责的四件事：
//   1. 名字 → WAV 路径的登记表（assets/data/audio.json）；
//   2. 音效池上限：超过 8 路就抢最老的一路（FF 的惯例是新音效优先，
//      打击感比一个旧音效的尾巴重要）；
//   3. BGM 单路 + 交叉淡化：两路同时响，一路渐弱一路渐强；
//   4. 解码结果缓存：同一个 WAV 只读盘解码一次。
//
// 与设备的关系：本类**拥有**设备（唯一所有权），初始化失败时整个音频失效，
// 但调用方仍可照常调用——所有播放方法都会静默返回，游戏不该因为没声卡起不来。
class AudioSystem {
public:
    // 同时发声的音效上限。8 路是 NES/GB 时代的常见值，也够覆盖
    // "脚步 + 受击 + 拾取 + UI" 这类叠加；再多会被混音糊成一片噪声。
    static constexpr int kMaxSfxVoices = 8;

    AudioSystem();

    // 测试专用：注入自己的设备实现。Init() 就不会再去 CreateAudioDevice()。
    //
    // 为什么留这个口子：音效池抢占、交叉淡化的端点、Stop 语义全都是**逻辑**，
    // 不需要真的发声就能验证。测试里塞一个记录调用的 FakeAudioDevice，
    // 就能断言"第 9 个音效抢走了第 1 个"，而且不依赖声卡、不依赖素材。
    explicit AudioSystem(std::unique_ptr<IAudioDevice> device);

    ~AudioSystem(); // 内部调用 Shutdown

    AudioSystem(const AudioSystem&) = delete;
    AudioSystem& operator=(const AudioSystem&) = delete;
    AudioSystem(AudioSystem&&) = delete;
    AudioSystem& operator=(AudioSystem&&) = delete;

    // 创建设备、打开输出、读取 audio.json。
    // 返回 false 表示没有可用的音频（无声运行），不是致命错误。
    bool Init();
    void Shutdown();

    // 每帧调用（Application::Update 里一次）。
    // 做三件事：让设备回收播完的实例 → 清理音效池里的失效槽位 → 推进 BGM 淡化。
    void Update(float deltaSeconds);

    // 播放一个音效（不循环）。name 可以是登记表里的名字，也可以直接是
    // 相对 assets 的路径（含 '/' 或以 .wav 结尾）。
    // 池满时抢占最老的一路；失败返回 kInvalidSound。
    [[nodiscard]] SoundHandle PlaySfx(std::string_view name, float volume = 1.0f);

    // 切换 BGM（循环）。fadeSeconds > 0 时与当前 BGM 交叉淡化。
    // 同名重复调用会**重新开始**——地图切换时重播主题曲是正常需求。
    void PlayBgm(std::string_view name, float fadeSeconds = 0.6f);

    // 停 BGM。fadeSeconds 内渐弱到静音后回收；0 表示立刻停。
    void StopBgm(float fadeSeconds = 0.6f);

    // 当前 BGM 的名字。淡出中、或没有 BGM 时为空。
    [[nodiscard]] std::string_view CurrentBgm() const noexcept { return m_BgmIn.name; }

    void SetBusVolume(AudioBus bus, float volume);
    [[nodiscard]] float BusVolume(AudioBus bus) const;

    // 设备是否可用。为 false 时上面所有播放方法都是空操作。
    [[nodiscard]] bool IsValid() const noexcept;

    // 池里正在响的音效数（不含 BGM）。
    [[nodiscard]] std::size_t ActiveSfxCount() const;

    // 已缓存的解码结果数量，调试 HUD 用。
    [[nodiscard]] std::size_t CachedSoundCount() const noexcept { return m_Sounds.size(); }

    // 从 JSON 文本加载登记表与音量。LoadConfig 读到文件后转交给它。
    //
    // 公开的理由：单测不该为了一个配置去准备临时文件；将来做热重载、
    // 或把配置打进资源包时，"从字符串加载"这条路本来也要有。
    bool LoadConfigFromJson(std::string_view json);

private:
    // 音效池槽位。
    //
    // sequence 只增不减，用来在池满时判定"谁最老"。
    // 不用时间戳：Update 的 delta 是可变的，时间戳会受丢帧影响，
    // 而"第几个播的"是纯粹的先后关系，永远不会算错。
    struct SfxSlot {
        SoundHandle handle = kInvalidSound;
        u64 sequence = 0;
    };

    // 一路 BGM 的淡化状态。
    //
    // 音量是"我们自己记的值"，因为设备不提供读取当前音量的接口——
    // 也不需要，淡化就是一个从 A 线性走到 B 的过程，本地记一份即可。
    struct Track {
        SoundHandle handle = kInvalidSound;
        std::string name;
        float volume = 0.0f; // 当前写进设备的音量
        float target = 0.0f; // 目标音量（0 = 渐弱到消失）
        float speed = 0.0f;  // 每秒变化量，0 表示不需要动
    };

    // 读 audio.json。失败只告警：没有登记表仍然可以用路径直接播。
    bool LoadConfig(std::string_view relativePath);

    // name → SoundData*。bgm 决定查哪张表。
    // 返回的指针在 AudioSystem 存活期间稳定（unordered_map 的节点不搬家），
    // 所以设备可以放心地只持有引用到 Play 返回为止。
    [[nodiscard]] const SoundData* Resolve(std::string_view name, bool bgm);

    void ReapFinishedSfx();
    void AdvanceTrack(Track& track, float deltaSeconds);
    void SetTrackFade(Track& track, float target, float seconds);
    void StopTrack(Track& track) noexcept;

    // 名字 → 路径的登记表。
    // 用 unordered_map 而不是排序数组：注册项数量随项目增长，线性查找没必要。
    std::unordered_map<std::string, std::string> m_SfxPaths;
    std::unordered_map<std::string, std::string> m_BgmPaths;

    // 解码缓存：key 是相对 assets 的路径。
    // 必须用 unordered_map（节点稳定）：value 的地址会被设备借用，
    // vector 扩容搬家的那一下就会让正在使用的指针悬空。
    std::unordered_map<std::string, SoundData> m_Sounds;

    // 已经警告过"名字未登记"的音效，避免每帧刷屏。只存名字，内存可忽略。
    std::unordered_set<std::string> m_MissingWarned;

    std::unique_ptr<IAudioDevice> m_Device;

    std::array<SfxSlot, kMaxSfxVoices> m_Sfx{};
    u64 m_Sequence = 0;

    Track m_BgmIn;  // 正在播放（或正在淡入）的 BGM
    Track m_BgmOut; // 正在淡出的旧 BGM

    bool m_Initialized = false;
};

} // namespace eva

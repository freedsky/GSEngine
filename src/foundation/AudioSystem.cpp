#include "foundation/AudioSystem.h"

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "platform/FileSystem.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace eva {
namespace {

using Json = nlohmann::json;

// 小于这个音量差就认为"已经到位"，直接跳到目标。
// 不这么做的话，渐变的最后一步会是一个极小的差值，
// 之后每帧都还在 SetVolume，白白调用。
constexpr float kVolumeEpsilon = 1.0f / 512.0f;

// 名字像不像路径。允许"登记表里没有、但直接给了路径"的写法：
// 测试和临时音效用得上，不必为了听一声先改 JSON。
bool LooksLikePath(std::string_view name) noexcept {
    return name.find('/') != std::string_view::npos || name.ends_with(".wav");
}

// 解析 {"名字": "路径", ...} 形式的表。下划线开头的键当作注释跳过。
void ParsePathTable(const Json& root, const char* key,
                    std::unordered_map<std::string, std::string>& out) {
    const auto it = root.find(key);
    if (it == root.end()) {
        return;
    }
    if (!it->is_object()) {
        EVA_LOG_ERROR("Audio: audio.json 的 \"{}\" 不是对象，已忽略", key);
        return;
    }

    for (const auto& item : it->items()) {
        const std::string& name = item.key();
        if (name.empty() || name.front() == '_') {
            continue;
        }
        if (!item.value().is_string()) {
            EVA_LOG_WARN("Audio: {} 表的 \"{}\" 不是字符串，已跳过", key, name);
            continue;
        }
        out[name] = item.value().get<std::string>();
    }
}

} // namespace

AudioSystem::AudioSystem() = default;

AudioSystem::AudioSystem(std::unique_ptr<IAudioDevice> device) : m_Device(std::move(device)) {}

AudioSystem::~AudioSystem() {
    Shutdown();
}

bool AudioSystem::Init() {
    if (m_Initialized) {
        return true;
    }

    if (!m_Device) {
        m_Device = CreateAudioDevice();
    }
    if (!m_Device || !m_Device->Init()) {
        // 没有声卡、被独占、或音频子系统坏了——都不该阻止游戏启动。
        EVA_LOG_WARN("Audio: 设备不可用，本次运行将无声");
        m_Device.reset();
        return false;
    }
    m_Initialized = true;

    // 登记表是可选的：读不到只降级成"只能按路径播放"，不影响设备。
    if (!LoadConfig("data/audio.json")) {
        EVA_LOG_WARN("Audio: 未能读取 data/audio.json，音效需要用路径调用");
    }

    EVA_LOG_INFO("Audio: 已就绪 | 音效池 {} 路 | 登记音效 {} 个、BGM {} 个", kMaxSfxVoices,
                 m_SfxPaths.size(), m_BgmPaths.size());
    return true;
}

void AudioSystem::Shutdown() {
    if (!m_Device) {
        m_Initialized = false;
        return;
    }

    // 先停声音、再关设备。反过来的话每一路流都会在设备关闭时被硬截断，
    // 退出时人类听不出来，但顺序对了排查问题更容易（也顺手避免了阶跃）。
    StopTrack(m_BgmIn);
    StopTrack(m_BgmOut);
    for (SfxSlot& slot : m_Sfx) {
        if (slot.handle != kInvalidSound) {
            m_Device->Stop(slot.handle);
        }
        slot = SfxSlot{};
    }

    m_Device->Shutdown();
    m_Device.reset();
    m_Sounds.clear();
    m_Initialized = false;
}

void AudioSystem::Update(float deltaSeconds) {
    if (!IsValid()) {
        return;
    }

    // 顺序很重要：先让设备回收播完的实例，池里那些句柄才真正失效。
    // 反过来的话 ReapFinishedSfx 看到的是上一帧的状态，槽位会多占一帧，
    // 池满时就会平白抢掉一个其实已经空了的槽。
    m_Device->Update();
    ReapFinishedSfx();

    // 旧的那路先推进：它淡到 0 就回收，把两路的名额让给新的。
    AdvanceTrack(m_BgmOut, deltaSeconds);
    AdvanceTrack(m_BgmIn, deltaSeconds);
}

SoundHandle AudioSystem::PlaySfx(std::string_view name, float volume) {
    if (!IsValid()) {
        return kInvalidSound;
    }

    const SoundData* sound = Resolve(name, /*bgm=*/false);
    if (!sound) {
        return kInvalidSound;
    }

    // 找空槽。设备已经回收的句柄也算空——那就是"这一路早就放完了"。
    SfxSlot* slot = nullptr;
    for (SfxSlot& candidate : m_Sfx) {
        if (candidate.handle == kInvalidSound || !m_Device->IsPlaying(candidate.handle)) {
            slot = &candidate;
            break;
        }
    }

    if (!slot) {
        // 池满：抢最老的一路。新音效优先是打击感的基本要求——
        // 玩家在意的是"这一刀有没有响"，不是"上一刀的回声还在不在"。
        slot = &m_Sfx[0];
        for (SfxSlot& candidate : m_Sfx) {
            if (candidate.sequence < slot->sequence) {
                slot = &candidate;
            }
        }
        m_Device->Stop(slot->handle);
        *slot = SfxSlot{};
    }

    const SoundHandle handle = m_Device->Play(*sound, AudioBus::Sfx, volume, /*loop=*/false);
    if (handle == kInvalidSound) {
        *slot = SfxSlot{};
        return kInvalidSound;
    }

    slot->handle = handle;
    slot->sequence = ++m_Sequence;
    return handle;
}

void AudioSystem::PlayBgm(std::string_view name, float fadeSeconds) {
    if (!IsValid()) {
        return;
    }

    const SoundData* sound = Resolve(name, /*bgm=*/true);
    if (!sound) {
        return;
    }

    // 最多两路。正在淡出的那一路如果还没消失，直接掐掉：
    // 三路叠加会出现"音量莫名的中间态"，玩家也分辨不出哪首在响。
    if (m_BgmOut.handle != kInvalidSound) {
        StopTrack(m_BgmOut);
    }

    // 当前这路转成淡出者。先搬运再清空，顺序反了就把 handle 丢了。
    if (m_BgmIn.handle != kInvalidSound) {
        m_BgmOut = std::move(m_BgmIn);
        m_BgmIn = Track{};
        SetTrackFade(m_BgmOut, /*target=*/0.0f, fadeSeconds);
    }

    // 即使原本没有 BGM 也从 0 淡入：从静音渐强比"啪一下满音量"自然得多。
    const float startVolume = fadeSeconds > 0.0f ? 0.0f : 1.0f;
    const SoundHandle handle = m_Device->Play(*sound, AudioBus::Bgm, startVolume, /*loop=*/true);
    if (handle == kInvalidSound) {
        EVA_LOG_ERROR("Audio: BGM 播放失败: {}", name);
        return;
    }

    m_BgmIn.handle = handle;
    m_BgmIn.name.assign(name.data(), name.size());
    m_BgmIn.volume = startVolume;
    SetTrackFade(m_BgmIn, /*target=*/1.0f, fadeSeconds);

    EVA_LOG_INFO("Audio: BGM -> {}（淡化 {:.2f}s）", m_BgmIn.name, static_cast<double>(fadeSeconds));
}

void AudioSystem::StopBgm(float fadeSeconds) {
    if (!IsValid() || m_BgmIn.handle == kInvalidSound) {
        return;
    }

    if (m_BgmOut.handle != kInvalidSound) {
        StopTrack(m_BgmOut);
    }

    m_BgmOut = std::move(m_BgmIn);
    m_BgmIn = Track{};
    SetTrackFade(m_BgmOut, /*target=*/0.0f, fadeSeconds);
    EVA_LOG_INFO("Audio: BGM 停止（淡化 {:.2f}s）", static_cast<double>(fadeSeconds));
}

void AudioSystem::SetBusVolume(AudioBus bus, float volume) {
    if (!IsValid()) {
        return;
    }
    m_Device->SetBusVolume(bus, volume);
}

float AudioSystem::BusVolume(AudioBus bus) const {
    if (!IsValid()) {
        return 0.0f;
    }
    return m_Device->BusVolume(bus);
}

bool AudioSystem::IsValid() const noexcept {
    return m_Device && m_Device->IsValid();
}

std::size_t AudioSystem::ActiveSfxCount() const {
    std::size_t count = 0;
    for (const SfxSlot& slot : m_Sfx) {
        if (slot.handle != kInvalidSound) {
            ++count;
        }
    }
    return count;
}

bool AudioSystem::LoadConfig(std::string_view relativePath) {
    const std::string full = AssetPaths::PathOf(relativePath);
    if (full.empty()) {
        EVA_LOG_ERROR("Audio: 资源根不可用，无法读取 {}", relativePath);
        return false;
    }

    const std::optional<std::string> text = FileSystem::ReadText(full);
    if (!text) {
        EVA_LOG_WARN("Audio: 读不到配置文件 {}", full);
        return false;
    }

    return LoadConfigFromJson(*text);
}

bool AudioSystem::LoadConfigFromJson(std::string_view json) {
    // 关掉异常：本工程从 FileSystem 开始就用返回值表达失败。
    const Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        EVA_LOG_ERROR("Audio: 配置不是合法的 JSON 对象");
        return false;
    }

    // 重新加载时先清空，否则改了 JSON 旧登记项还会留着。
    m_SfxPaths.clear();
    m_BgmPaths.clear();
    ParsePathTable(root, "sfx", m_SfxPaths);
    ParsePathTable(root, "bgm", m_BgmPaths);

    // 音量是可选项：没写就保持设备默认（全 1.0）。
    if (const auto volumes = root.find("volumes");
        volumes != root.end() && volumes->is_object()) {
        const auto read = [&volumes](const char* key, float fallback) {
            const auto value = volumes->find(key);
            return (value != volumes->end() && value->is_number())
                       ? value->get<float>()
                       : fallback;
        };

        SetBusVolume(AudioBus::Master, read("master", BusVolume(AudioBus::Master)));
        SetBusVolume(AudioBus::Bgm, read("bgm", BusVolume(AudioBus::Bgm)));
        SetBusVolume(AudioBus::Sfx, read("sfx", BusVolume(AudioBus::Sfx)));
    }

    return true;
}

const SoundData* AudioSystem::Resolve(std::string_view name, bool bgm) {
    if (name.empty()) {
        return nullptr;
    }

    const auto& table = bgm ? m_BgmPaths : m_SfxPaths;

    std::string path;
    if (const auto it = table.find(std::string(name)); it != table.end()) {
        path = it->second;
    } else if (LooksLikePath(name)) {
        path = std::string(name);
    } else {
        // 每个未登记的名字只警告一次：PlaySfx 可能每帧都被调用，
        // 每次都打一行日志会把控制台冲掉，反而盖住真正的错误。
        if (m_MissingWarned.insert(std::string(name)).second) {
            EVA_LOG_WARN("Audio: 未登记的名字 \"{}\"（audio.json 的 {} 表里没有，也不像路径）", name,
                         bgm ? "bgm" : "sfx");
        }
        return nullptr;
    }

    // 解码结果按路径缓存。同一段 WAV 反复播不会重复读盘。
    // 指针稳定：unordered_map 的节点不搬家，设备借用它是安全的。
    if (const auto it = m_Sounds.find(path); it != m_Sounds.end()) {
        return &it->second;
    }

    const std::string full = AssetPaths::PathOf(path);
    if (full.empty()) {
        EVA_LOG_ERROR("Audio: 资源根不可用，无法解析 {}", path);
        return nullptr;
    }

    std::optional<SoundData> sound = m_Device->LoadWav(full);
    if (!sound) {
        return nullptr; // LoadWav 已经打过具体原因
    }

    const auto inserted = m_Sounds.emplace(path, std::move(*sound));
    return &inserted.first->second;
}

void AudioSystem::ReapFinishedSfx() {
    for (SfxSlot& slot : m_Sfx) {
        if (slot.handle != kInvalidSound && !m_Device->IsPlaying(slot.handle)) {
            slot = SfxSlot{};
        }
    }
}

void AudioSystem::SetTrackFade(Track& track, float target, float seconds) {
    if (track.handle == kInvalidSound) {
        return;
    }

    track.target = target;
    const float distance = std::abs(target - track.volume);

    if (seconds <= 0.0f || distance < kVolumeEpsilon) {
        // 不需要渐变：直接落到目标。target 为 0 时顺手回收这一路。
        track.volume = target;
        track.speed = 0.0f;
        if (target <= 0.0f) {
            StopTrack(track);
            return;
        }
        m_Device->SetVolume(track.handle, track.volume);
        return;
    }

    // 用"距离 ÷ 时长"当速度，而不是固定速度：
    // 交叉淡化里两路的初始距离不同，固定速度会让它们不同时结束——
    // 一个已经没了、另一个还在响，就听成了断层而不是交接。
    track.speed = distance / seconds;
}

void AudioSystem::AdvanceTrack(Track& track, float deltaSeconds) {
    if (track.handle == kInvalidSound || track.speed <= 0.0f || deltaSeconds <= 0.0f) {
        return;
    }

    const float step = track.speed * deltaSeconds;
    if (track.volume < track.target) {
        track.volume = std::min(track.target, track.volume + step);
    } else {
        track.volume = std::max(track.target, track.volume - step);
    }

    if (track.volume <= 0.0f && track.target <= 0.0f) {
        StopTrack(track);
        return;
    }

    m_Device->SetVolume(track.handle, track.volume);

    if (track.volume == track.target) {
        track.speed = 0.0f; // 到位了，别每帧再调一次 SetVolume
    }
}

void AudioSystem::StopTrack(Track& track) noexcept {
    if (track.handle != kInvalidSound && m_Device) {
        m_Device->Stop(track.handle);
    }
    track = Track{};
}

} // namespace eva

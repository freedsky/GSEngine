#include "platform/backend/SDLAudio.h"

#include "core/Log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <limits>
#include <string>
#include <utility>

namespace eva {
namespace {

float Clamp01(float value) noexcept {
    if (!(value > 0.0f)) return 0.0f; // 顺带挡住 NaN
    if (value > 1.0f) return 1.0f;
    return value;
}

constexpr int BytesPerSample(SampleFormat format) noexcept {
    switch (format) {
        case SampleFormat::U8: return 1;
        case SampleFormat::S16: return 2;
        case SampleFormat::F32: return 4;
    }
    return 0;
}

// 一"帧" = 所有声道同一时刻的采样，字节数决定队列阈值换算。
constexpr int FrameBytes(const AudioSpec& spec) noexcept {
    return BytesPerSample(spec.format) * spec.channels;
}

// 我们的格式 -> SDL 的格式。
// 不处理大小端：SDL_AUDIO_S16 / SDL_AUDIO_F32 都是"本机字节序"的别名，
// 而 SDL_LoadWAV 读出来的 PCM 也已经归一化到本机字节序。
SDL_AudioFormat ToSDLFormat(SampleFormat format) noexcept {
    switch (format) {
        case SampleFormat::U8: return SDL_AUDIO_U8;
        case SampleFormat::S16: return SDL_AUDIO_S16;
        case SampleFormat::F32: return SDL_AUDIO_F32;
    }
    return SDL_AUDIO_UNKNOWN;
}

// SDL 的格式 -> 我们的格式。查位深而不是直接比常量：
// WAV 里可能写 S16LE / S16BE / S32，用 SDL_AUDIO_BITSIZE 一网打尽，
// 比列一堆 if (format == SDL_AUDIO_S16LE || ...) 更难漏。
std::optional<SampleFormat> FromSDLFormat(SDL_AudioFormat format) noexcept {
    const int bits = SDL_AUDIO_BITSIZE(format);
    if (SDL_AUDIO_ISFLOAT(format)) {
        return bits == 32 ? std::optional<SampleFormat>(SampleFormat::F32) : std::nullopt;
    }
    if (bits == 16) return SampleFormat::S16;
    if (bits == 8) return SampleFormat::U8;
    return std::nullopt;
}

// 只用于日志的可读性。设备格式不参与任何判断——我们请求的格式不被采纳时
// 也不需要"修正"，绑定那一刻 SDL 会把每路流转换到设备真实格式。
const char* FormatName(SDL_AudioFormat format) noexcept {
    const int bits = SDL_AUDIO_BITSIZE(format);
    if (SDL_AUDIO_ISFLOAT(format)) return bits == 32 ? "F32" : "F64";
    switch (bits) {
        case 8: return "U8";
        case 16: return "S16";
        case 32: return "S32";
    }
    return "未知格式";
}

SDL_AudioSpec ToSDLSpec(const AudioSpec& spec) noexcept {
    SDL_AudioSpec out{};
    out.format = ToSDLFormat(spec.format);
    out.channels = spec.channels;
    out.freq = spec.sampleRate;
    return out;
}

} // namespace

SDLAudioDevice::~SDLAudioDevice() {
    // 用户忘了调 Shutdown 也不能漏释放：设备句柄比流更危险，
    // 留着它会在 SDL_Quit 之后变成悬空。
    Shutdown();
}

bool SDLAudioDevice::Init() {
    if (m_Device != 0) {
        return true;
    }

    // SDL_InitSubSystem 在 SDL 尚未初始化时会先把 SDL 本身拉起来，
    // 所以这里不依赖 SDLWindow 的初始化顺序。
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        EVA_LOG_ERROR("SDLAudio: SDL_INIT_AUDIO 失败: {}", SDL_GetError());
        return false;
    }

    // 请求格式只是"提示"，设备不保证采纳——所以下面会再查一次真实格式。
    SDL_AudioSpec want{};
    want.format = SDL_AUDIO_F32;
    want.channels = kDeviceChannels;
    want.freq = kDeviceSampleRate;

    const SDL_AudioDeviceID device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &want);
    if (device == 0) {
        EVA_LOG_ERROR("SDLAudio: 打开默认输出设备失败: {}", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return false;
    }
    m_Device = static_cast<u32>(device);

    // 设备打开即处于**非暂停**状态（SDL3 与 SDL2 不同），
    // 但没绑定流之前不会有任何输出，所以这里不需要 resume。
    SDL_AudioSpec have{};
    int sampleFrames = 0;
    if (SDL_GetAudioDeviceFormat(device, &have, &sampleFrames)) {
        if (have.format == want.format && have.channels == want.channels && have.freq == want.freq) {
            EVA_LOG_INFO("SDLAudio: 设备已就绪 | {} Hz {} ch {} | 缓冲 {} 帧", have.freq,
                         have.channels, FormatName(have.format), sampleFrames);
        } else {
            // 不是失败，也不是"我们让了步"：Windows 的音频端点有自己的原生格式
            // （常见是 7.1 = 8 声道，或 44.1kHz），SDL 直接沿用了它。
            // 每路流在 SDL_BindAudioStream 时会把自己的输出端设成这个格式，
            // 转换（含声道数、采样率、位深）全在 SDL 内部完成，音质不受影响。
            EVA_LOG_INFO("SDLAudio: 设备原生格式 {} Hz {} ch {}（请求 {} Hz {} ch F32 未被采纳，不影响播放）",
                         have.freq, have.channels, FormatName(have.format), want.freq,
                         want.channels);
        }
    }

    EVA_LOG_INFO("SDLAudio: 混音由 SDL 音频线程完成 | 每路声音一个独立流并绑定到同一设备");
    return true;
}

void SDLAudioDevice::Shutdown() {
    const std::size_t active = m_Voices.size();
    while (!m_Voices.empty()) {
        DestroyVoice(m_Voices.size() - 1);
    }

    if (m_Device == 0) {
        return;
    }

    // 顺序：先关设备，再退子系统。
    SDL_CloseAudioDevice(static_cast<SDL_AudioDeviceID>(m_Device));
    m_Device = 0;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    EVA_LOG_INFO("SDLAudio: 设备已关闭（回收 {} 路）", active);
}

std::optional<SoundData> SDLAudioDevice::LoadWav(std::string_view path) {
    if (path.empty()) {
        EVA_LOG_WARN("SDLAudio::LoadWav: 路径为空");
        return std::nullopt;
    }

    // SDL 要 C 字符串；这里多一次拷贝，换来调用方可以传 string_view 的任意片段。
    const std::string file(path);

    SDL_AudioSpec spec{};
    Uint8* buffer = nullptr;
    Uint32 length = 0;
    if (!SDL_LoadWAV(file.c_str(), &spec, &buffer, &length)) {
        EVA_LOG_ERROR("SDLAudio: 读取 WAV 失败 {}: {}", file, SDL_GetError());
        return std::nullopt;
    }

    const std::optional<SampleFormat> format = FromSDLFormat(spec.format);
    if (!format) {
        EVA_LOG_ERROR("SDLAudio: 不支持的采样格式（{} bit, float={}），只接受 U8/S16/F32: {}",
                      static_cast<int>(SDL_AUDIO_BITSIZE(spec.format)),
                      SDL_AUDIO_ISFLOAT(spec.format) != 0, file);
        SDL_free(buffer);
        return std::nullopt;
    }

    const int frameBytes = BytesPerSample(*format) * spec.channels;
    if (spec.freq <= 0 || spec.channels <= 0 || frameBytes <= 0 || length == 0) {
        EVA_LOG_ERROR("SDLAudio: WAV 头信息不合法（{} Hz, {} ch）: {}", spec.freq, spec.channels,
                      file);
        SDL_free(buffer);
        return std::nullopt;
    }

    SoundData out;
    out.spec.sampleRate = spec.freq;
    out.spec.channels = spec.channels;
    out.spec.format = *format;
    // data 块长度必须是整帧的倍数，否则循环接缝处的 loopOffset 会落在半帧上，
    // 之后每次补料都被 SDL 拒收（"Can't add partial sample frames"）。
    // 尾巴上不足一帧的字节本来就是无声的碎片，直接丢掉。
    const Uint32 frameAligned = length - (length % static_cast<Uint32>(frameBytes));
    out.pcm.assign(buffer, buffer + frameAligned);
    SDL_free(buffer); // 数据已经拷进 vector，SDL 的缓冲区必须还回去

    out.duration =
        static_cast<float>(frameAligned / frameBytes) / static_cast<float>(spec.freq);
    if (!out.IsValid()) {
        EVA_LOG_ERROR("SDLAudio: 解码结果为空: {}", file);
        return std::nullopt;
    }

    EVA_LOG_INFO("SDLAudio: 已加载 {} | {} Hz {} ch {} | {} KB | {:.2f}s", file, out.spec.sampleRate,
                 out.spec.channels, BytesPerSample(out.spec.format) * 8, out.pcm.size() / 1024,
                 out.duration);
    return out;
}

SoundHandle SDLAudioDevice::Play(const SoundData& sound, AudioBus bus, float volume, bool loop) {
    if (m_Device == 0) {
        // 没有声卡也能玩：静默失败，不写日志刷屏。
        return kInvalidSound;
    }
    if (!sound.IsValid()) {
        EVA_LOG_WARN("SDLAudio::Play: SoundData 无效，忽略");
        return kInvalidSound;
    }
    if (!IsValidBus(bus)) {
        EVA_LOG_WARN("SDLAudio::Play: 未知总线 {}，忽略", static_cast<int>(bus));
        return kInvalidSound;
    }
    if (sound.pcm.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        EVA_LOG_ERROR("SDLAudio::Play: PCM 超过 2GB，SDL 接口按 int 计长，拒绝播放");
        return kInvalidSound;
    }

    const SDL_AudioSpec src = ToSDLSpec(sound.spec);

    // dst 传 nullptr：绑定到设备时 SDL 会把输出端设成设备真实格式。
    // 这样我们不必关心设备到底是 F32 还是 S16、48k 还是 44.1k。
    SDL_AudioStream* stream = SDL_CreateAudioStream(&src, nullptr);
    if (!stream) {
        EVA_LOG_ERROR("SDLAudio::Play: 创建流失败: {}", SDL_GetError());
        return kInvalidSound;
    }

    const SDL_AudioDeviceID device = static_cast<SDL_AudioDeviceID>(m_Device);
    if (!SDL_BindAudioStream(device, stream)) {
        EVA_LOG_ERROR("SDLAudio::Play: 绑定流失败: {}", SDL_GetError());
        SDL_DestroyAudioStream(stream);
        return kInvalidSound;
    }

    Voice voice;
    voice.handle = m_NextHandle++;
    if (m_NextHandle == kInvalidSound) {
        m_NextHandle = 1; // 绕回 0 时跳过：0 是"无效句柄"
    }
    voice.stream = stream;
    voice.bus = bus;
    voice.volume = Clamp01(volume);
    voice.loop = loop;
    voice.bytesPerSecond = sound.spec.sampleRate * FrameBytes(sound.spec);
    voice.srcFrameBytes = FrameBytes(sound.spec);
    if (loop) {
        // 只有循环需要在设备里反复喂，才留一份自己的拷贝。
        // 非循环的播放数据 Put 一次就进了 SDL 的队列，源数据可以立刻释放。
        voice.pcm = sound.pcm;
    }

    const u32 handle = voice.handle;
    m_Voices.push_back(std::move(voice));

    Voice& added = m_Voices.back();
    ApplyGain(added);

    // 首帧喂多少：
    //   - 非循环：全部。它只播一遍，队列里有全部数据才不会被"到时没数据"憋住。
    //   - 循环：只喂到缓冲目标（0.5 秒），剩下的交给 RefillLoop 按需补。
    //     直接把整段塞进去，一首 3 分钟的 BGM 就会在队列里压几十 MB，
    //     而这几十 MB 一点用都没有——反正迟早还是要靠补料续。
    int firstBytes = static_cast<int>(sound.pcm.size());
    if (loop) {
        const int target = RefillTargetBytes(added);
        if (target > 0 && target < firstBytes) {
            firstBytes = target;
        }
    }
    // 非循环走的是"整段一次喂完"：LoadWav 已经把 data 块截到整帧，
    // 这里再对齐一次是给"素材不是从 LoadWav 来的"留的后路——
    // SDL 对半个采样帧是整段拒收，宁可少播末尾不到一帧的静音，
    // 也不要整条音效变成哑的。
    firstBytes = AlignDownToFrame(firstBytes, added.srcFrameBytes);
    if (firstBytes <= 0) {
        EVA_LOG_ERROR("SDLAudio::Play: 数据不足一帧（{} 字节），忽略", sound.pcm.size());
        DestroyVoice(m_Voices.size() - 1);
        return kInvalidSound;
    }

    if (!SDL_PutAudioStreamData(added.stream, sound.pcm.data(), firstBytes)) {
        EVA_LOG_ERROR("SDLAudio::Play: 写入数据失败: {}", SDL_GetError());
        DestroyVoice(m_Voices.size() - 1);
        return kInvalidSound;
    }

    if (loop) {
        // 已经喂到哪，下一次补料就从哪续。
        added.loopOffset = static_cast<std::size_t>(firstBytes) % added.pcm.size();
    }

    EVA_LOG_TRACE("SDLAudio: 播放 handle={} bus={} loop={} vol={:.2f} | 活跃 {} 路", handle,
                  static_cast<int>(bus), loop, added.volume, m_Voices.size());
    return handle;
}

void SDLAudioDevice::Stop(SoundHandle handle) {
    const std::size_t index = FindIndex(handle);
    if (index == kNoVoice) {
        // 已播完自动回收，再 Stop 一次是常态，不是错误。
        return;
    }
    DestroyVoice(index);
}

void SDLAudioDevice::SetVolume(SoundHandle handle, float volume) {
    const std::size_t index = FindIndex(handle);
    if (index == kNoVoice) {
        return; // 与 Stop 同理：可能刚好播完被回收了
    }
    // 存的是"单次音量"原值，最终值在 ApplyGain 里和总线相乘。
    // 这样之后调总线音量时，这一路的音量不会被重复乘进去。
    m_Voices[index].volume = Clamp01(volume);
    ApplyGain(m_Voices[index]);
}

bool SDLAudioDevice::IsPlaying(SoundHandle handle) const {
    return FindIndex(handle) != kNoVoice;
}

void SDLAudioDevice::StopAll() {
    const std::size_t active = m_Voices.size();
    while (!m_Voices.empty()) {
        DestroyVoice(m_Voices.size() - 1);
    }
    if (active > 0) {
        EVA_LOG_INFO("SDLAudio: 已停止全部 {} 路", active);
    }
}

void SDLAudioDevice::SetBusVolume(AudioBus bus, float volume) {
    if (!IsValidBus(bus)) {
        EVA_LOG_WARN("SDLAudio::SetBusVolume: 未知总线 {}", static_cast<int>(bus));
        return;
    }
    m_BusVolume[BusIndex(bus)] = Clamp01(volume);

    // gain 是存在每一路流上的，改总线不会自动传播——必须自己遍历。
    // Master 影响所有路，其他总线只影响自己那几路。
    for (Voice& voice : m_Voices) {
        if (bus == AudioBus::Master || voice.bus == bus) {
            ApplyGain(voice);
        }
    }
}

float SDLAudioDevice::BusVolume(AudioBus bus) const {
    if (!IsValidBus(bus)) {
        return 0.0f;
    }
    return m_BusVolume[BusIndex(bus)];
}

void SDLAudioDevice::Update() {
    for (std::size_t i = 0; i < m_Voices.size();) {
        Voice& voice = m_Voices[i];
        const int queued = SDL_GetAudioStreamQueued(voice.stream);

        if (queued < 0) {
            EVA_LOG_WARN("SDLAudio: 查询队列失败，回收 handle={}: {}", voice.handle, SDL_GetError());
            DestroyVoice(i); // swap-erase 后当前位置已经是另一个 Voice，不能 ++i
            continue;
        }

        if (!voice.loop) {
            // 播完的判定：队列里只剩"转换器尾差"就算播完，而不是等 queued == 0。
            //
            // 为什么不能等 0：SDL 的音频线程按**输出块**拉数据，src 队列剩到
            // 不足一帧输出所需时，转换器永远凑不出完整块，这几个字节既不会被
            // 消费也不会消失。实测（48kHz 2ch 设备 + 22050Hz 单声道 S16 素材）
            // 队列恒停在 14 字节 = 7 个源帧，0.07 秒的音效播完 2 秒后仍占着
            // 槽位——音效池被假活跃路数挤满，新音效只能互相抢占。
            //
            // 阈值取 16 个源帧：比尾差上界大（上界 ≈ 采样率比 × 1 帧，8kHz 素材
            // 上混到 48kHz 约 6 帧），比最短音效的总字节小几个数量级（0.04s ≈
            // 880 帧）；队列数据是整块 Put 进去的，播放中不可能低于它——不会
            // 提前截断产生咔哒声。真有设备能排空的话 queued == 0 也被 <= 覆盖。
            const int tailBytes = voice.srcFrameBytes * 16;
            if (queued <= tailBytes) {
                EVA_LOG_TRACE("SDLAudio: handle={} 播放完毕，回收（queued={}）", voice.handle,
                              queued);
                DestroyVoice(i);
                continue;
            }
            ++i;
            continue;
        }

        // 循环：低于缓冲目标就补差额，宁可多存半秒也不能让它空。
        // 一帧掉到 0 会让循环接缝处出现一段静音，比多占点内存难受得多。
        if (queued < RefillTargetBytes(voice)) {
            RefillLoop(voice);
        }
        ++i;
    }
}

std::size_t SDLAudioDevice::FindIndex(SoundHandle handle) const noexcept {
    if (handle == kInvalidSound) {
        return kNoVoice;
    }
    for (std::size_t i = 0; i < m_Voices.size(); ++i) {
        if (m_Voices[i].handle == handle) {
            return i;
        }
    }
    return kNoVoice;
}

float SDLAudioDevice::EffectiveGain(const Voice& voice) const noexcept {
    const float master = m_BusVolume[BusIndex(AudioBus::Master)];
    const float bus = m_BusVolume[BusIndex(voice.bus)];
    return Clamp01(master * bus * voice.volume);
}

void SDLAudioDevice::ApplyGain(Voice& voice) noexcept {
    if (!voice.stream) {
        return;
    }
    // 失败没有补救手段（流是合法的，参数也在 0..1），不值得为它留分支和日志。
    (void)SDL_SetAudioStreamGain(voice.stream, EffectiveGain(voice));
}

void SDLAudioDevice::DestroyVoice(std::size_t index) noexcept {
    if (index >= m_Voices.size()) {
        return;
    }

    Voice& voice = m_Voices[index];
    if (voice.stream) {
        // 先解绑再销毁：反过来没有对象可解绑，设备上就留着悬空指针。
        SDL_UnbindAudioStream(voice.stream);
        SDL_DestroyAudioStream(voice.stream);
        voice.stream = nullptr;
    }

    // swap-erase：活跃声音数量是个位数，顺序无关紧要，
    // 但这样能 O(1) 回收且不让 vector 反复缩容/扩容。
    if (index + 1 != m_Voices.size()) {
        std::swap(m_Voices[index], m_Voices.back());
    }
    m_Voices.pop_back();
}

int SDLAudioDevice::RefillTargetBytes(const Voice& voice) const noexcept {
    const double bytes =
        static_cast<double>(voice.bytesPerSecond) * static_cast<double>(kLoopRefillSeconds);
    const int frame = voice.srcFrameBytes;
    const int target = AlignDownToFrame(static_cast<int>(bytes), frame);
    if (target < frame) {
        return frame; // 极小采样率下别退化成 0，否则永远补不进去
    }
    return target;
}

void SDLAudioDevice::RefillLoop(Voice& voice) {
    if (!voice.stream || voice.pcm.empty()) {
        return;
    }

    // 只补差额，不"再喂一整份"。
    //
    // 为什么差额这么重要：若每次都 Put 一整份，当循环比缓冲目标短（0.1 秒的音效）
    // 时，补完仍然低于目标，下一帧又补，队列会以每秒数倍的速度增长——
    // 声音越来越滞后，内存也一直涨。补差额的话，补完恰好等于目标，天然收敛。
    //
    // 另一个好处是长循环不会多存一份：60 秒的 BGM 只在剩 0.5 秒时补 0.5 秒，
    // 而不是把整段再塞一遍。
    const int total = static_cast<int>(voice.pcm.size());
    const int frame = voice.srcFrameBytes;
    int need = RefillTargetBytes(voice) - SDL_GetAudioStreamQueued(voice.stream);
    if (need <= 0) {
        return;
    }
    // 目标与队列都对齐了，两者之差却是整帧——但设备端消费的是**转换后**的字节，
    // 换算回源格式时可能落半帧上。这里再对齐一次，保证 chunk 永远是整帧。
    if (frame > 0) {
        need = AlignDownToFrame(need, frame);
        if (need <= 0) {
            return;
        }
    }

    while (need > 0) {
        // 每次最多喂到 pcm 末尾，跨过终点就绕回开头——这正好就是循环本身。
        const int offset = static_cast<int>(voice.loopOffset);
        int chunk = (total - offset) < need ? (total - offset) : need;
        if (frame > 0) {
            chunk = AlignDownToFrame(chunk, frame);
            if (chunk <= 0) {
                return; // pcm 本身不足一帧：不可能是我们加载出来的数据，别死循环
            }
        }

        if (!SDL_PutAudioStreamData(voice.stream, voice.pcm.data() + offset, chunk)) {
            // 失败大概率是内存不足或流已被销毁。队列每帧都可能偏少，
            // 不加标记会以帧率刷屏，所以整局只告警一次。
            static bool loggedOnce = false;
            if (!loggedOnce) {
                loggedOnce = true;
                EVA_LOG_ERROR("SDLAudio: 循环补料失败（后续同类错误不再打印）: {}",
                              SDL_GetError());
            }
            return; // 别在失败的流上死循环
        }

        voice.loopOffset = static_cast<std::size_t>(offset + chunk) % voice.pcm.size();
        need -= chunk;
    }
}

// 工厂。放在后端文件里，上层（foundation）只 include platform/Audio.h，
// 换成别的后端时只需要换这一处实现。
std::unique_ptr<IAudioDevice> CreateAudioDevice() {
    return std::make_unique<SDLAudioDevice>();
}

} // namespace eva

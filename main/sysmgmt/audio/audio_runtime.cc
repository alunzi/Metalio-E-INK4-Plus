#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <esp_log.h>
#include "audio_runtime.h"
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/board/board.h"
#include "sysmgmt/system_state.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "AudioRuntime";

// 本地录音（录音笔/语音待办）的前端净化：16 kHz 窄带经蓝牙芯片麦克风，
// 远场拾音偏小且带低频环境噪声，直接存盘/送 ASR 容易识别错。
// 这里只处理本地录音路径，不影响语音助手的采集链路。
namespace {

struct RecordingPostProcess {
    // 一阶高通 ~80 Hz，去直流与桌面/空调低频轰鸣。
    static constexpr float kHighPassAlpha = 0.9686f;
    // 轻预加重：提升 2 kHz 以上频段，补偿 16 kHz 窄带录音发闷、辅音不清。
    static constexpr float kPreEmphasis = 0.45f;
    // 目标语音 RMS 约 -24 dBFS；低于门限的底噪不提升，避免把嘶声放大。
    static constexpr float kTargetRms = 0.06f;
    static constexpr float kNoiseGate = 0.005f;
    static constexpr float kMaxGain = 2.5f;
    static constexpr std::size_t kMaxFrameSamples = 512;

    float hp_x1 = 0.0f;
    float hp_y1 = 0.0f;
    float pre_x1 = 0.0f;
    float rms_env = 0.0f;
    float gain = 1.0f;

    void Reset() { *this = RecordingPostProcess{}; }

    void Process(int16_t* pcm, std::size_t samples) {
        if (pcm == nullptr || samples == 0 || samples > kMaxFrameSamples) {
            return;
        }
        std::array<float, kMaxFrameSamples> filtered{};
        float energy = 0.0f;
        for (std::size_t i = 0; i < samples; ++i) {
            const float x = static_cast<float>(pcm[i]) / 32768.0f;
            const float hp = kHighPassAlpha * (hp_y1 + x - hp_x1);
            hp_x1 = x;
            hp_y1 = hp;
            const float pe = hp - kPreEmphasis * pre_x1;
            pre_x1 = hp;
            filtered[i] = pe;
            energy += pe * pe;
        }
        const float rms = std::sqrt(energy / static_cast<float>(samples));
        rms_env = rms_env * 0.80f + rms * 0.20f;
        float target = 1.0f;
        if (rms_env > kNoiseGate && rms_env < kTargetRms) {
            target = std::min(kMaxGain, kTargetRms / rms_env);
        }
        if (target > gain) {
            gain = std::min(target, gain + 0.08f);   // 提升慢一点，避免底噪突然被顶起
        } else {
            gain = std::max(target, gain - 0.05f);
        }
        for (std::size_t i = 0; i < samples; ++i) {
            // tanh 软限幅：小信号近似线性，大信号封顶在 0.95 防削波。
            const float y = 0.95f * std::tanh(filtered[i] * gain / 0.95f);
            const long v = std::lround(y * 32768.0f);
            pcm[i] = static_cast<int16_t>(std::clamp<long>(v, -32768, 32767));
        }
    }
};

RecordingPostProcess s_recording_post;  // 由 AudioRuntime::mutex_ 保护

}  // namespace
static constexpr uint32_t kNetworkClients =
    static_cast<uint32_t>(AudioClient::Assistant) | static_cast<uint32_t>(AudioClient::WorkBuddy);

AudioRuntime& AudioRuntime::GetInstance() {
    static AudioRuntime instance;
    return instance;
}

void AudioRuntime::Configure(AudioServiceCallbacks callbacks) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    service_.SetCallbacks(callbacks);
}

bool AudioRuntime::Acquire(AudioClient client, std::function<bool()> still_needed) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (still_needed && !still_needed()) {
        return false;
    }
    const auto bit = static_cast<uint32_t>(client);
    release_pending_.fetch_and(~bit, std::memory_order_acq_rel);
    clients_ |= bit;
    EnsureStarted();
    if (!running_ || (still_needed && !still_needed())) {
        ReleaseClients(bit);
        return false;
    }
    return true;
}

void AudioRuntime::Release(AudioClient client) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    ReleaseClients(static_cast<uint32_t>(client));
}

void AudioRuntime::ReleaseClients(uint32_t clients) {
    // 调用方持锁；保留联网标记，直到采集与编解码任务真正退出。
    const auto previous = clients_.load();
    const auto remaining = previous & ~clients;
    clients_.store(remaining | (previous & clients & kNetworkClients));
    if (remaining == 0) {
        StopIfRunning();
    }
    clients_.store(remaining, std::memory_order_release);
}

void AudioRuntime::RequestRelease(AudioClient client) {
    release_pending_.fetch_or(static_cast<uint32_t>(client), std::memory_order_release);
    RetryPendingReleases();
}

void AudioRuntime::RetryPendingReleases() {
    if (release_pending_.load(std::memory_order_acquire) == 0 || release_queued_.exchange(true)) {
        return;
    }
    if (!TaskExecutor::Schedule(
            [this]() {
                {
                    // 重新申请会在同一把锁内清除该调用方的旧释放请求。
                    std::lock_guard<std::recursive_mutex> lock(mutex_);
                    const auto released = release_pending_.exchange(0, std::memory_order_acq_rel);
                    if (released != 0) {
                        ReleaseClients(released);
                    }
                }
                release_queued_.store(false, std::memory_order_release);
                RetryPendingReleases();
            },
            TaskDomain::Audio)) {
        release_queued_.store(false, std::memory_order_release);
    }
}

void AudioRuntime::DropLocalPlayback(bool release_hardware) {
    if (!local_playback_owner_.exchange(nullptr)) {
        return;
    }
    clients_.fetch_and(~static_cast<uint32_t>(AudioClient::AppPlayback), std::memory_order_acq_rel);
    if (release_hardware) {
        if (auto* codec = Board::GetInstance().GetAudioCodec()) {
            codec->ReleaseHardware();
        }
    }
}

bool AudioRuntime::AcquireLocalPlayback(void* owner, bool skip_idle_check) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!owner || clients_.load() || running_.load() ||
        (!skip_idle_check && SystemState::GetInstance().Device() != kDeviceStateIdle) ||
        !BluetoothAudio_ModeReady()) {
        return false;
    }
    auto* codec = Board::GetInstance().GetAudioCodec();
    if (!codec || codec->output_channels() != 1) {
        return false;
    }
    try {
        codec->Start();
    } catch (...) {
        codec->ReleaseHardware();
        throw;
    }
    if (!codec->HardwareReady()) {
        return false;
    }
    clients_.fetch_or(static_cast<uint32_t>(AudioClient::AppPlayback), std::memory_order_acq_rel);
    local_playback_owner_.store(owner);
    return true;
}

bool AudioRuntime::AcquireLocalRecording(void* owner) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    auto* codec = Board::GetInstance().GetAudioCodec();
    if (!codec || codec->input_sample_rate() != 16000 ||
        (codec->input_channels() != 1 && !(codec->input_channels() == 2 && codec->input_reference()))) {
        return false;
    }
    if (!AcquireLocalPlayback(owner)) {
        return false;
    }
    s_recording_post.Reset();
    return true;
}

bool AudioRuntime::ReadLocalRecording(void* owner, std::vector<int16_t>& pcm) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!owner || local_playback_owner_.load() != owner || !BluetoothAudio_ModeReady()) {
        return false;
    }
    auto* codec = Board::GetInstance().GetAudioCodec();
    if (!codec || !codec->HardwareReady()) {
        return false;
    }
    const size_t channels = codec->input_channels();
    pcm.resize(320 * channels);
    if (!codec->InputData(pcm)) {
        return false;
    }
    if (channels == 2) {
        for (size_t i = 0; i < 320; ++i) {
            pcm[i] = pcm[i * 2];
        }
        pcm.resize(320);
    }
    s_recording_post.Process(pcm.data(), pcm.size());
    return true;
}

bool AudioRuntime::WriteLocalPlayback(void* owner, std::vector<int16_t>& pcm) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!owner || local_playback_owner_.load() != owner || !BluetoothAudio_ModeReady()) {
        return false;
    }
    auto* codec = Board::GetInstance().GetAudioCodec();
    return codec && codec->HardwareReady() && codec->OutputData(pcm);
}

void AudioRuntime::ReleaseLocalPlayback(void* owner) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!owner || local_playback_owner_.load() != owner) {
        return;
    }
    DropLocalPlayback(true);
}

void AudioRuntime::EnsureStarted() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    DropLocalPlayback(false);
    if (!BluetoothAudio_ModeReady()) {
        BluetoothAudio_RequestModeInit();
        return;
    }
    if (!initialized_) {
        auto* codec = Board::GetInstance().GetAudioCodec();
        if (codec == nullptr) {
            ESP_LOGE(TAG, "operation=start stage=codec result=unavailable");
            return;
        }
        if (!service_.Initialize(codec)) {
            return;
        }
        initialized_ = true;
    }
    if (!running_) {
        service_.Start();
        if (!service_.IsStarted()) {
            ESP_LOGE(TAG, "operation=start stage=service result=failed");
            return;
        }
        running_.store(true, std::memory_order_release);
        TaskExecutor::SetRetained(TaskDomain::Audio, true);
        ESP_LOGI(TAG, "service started");
    }
}

void AudioRuntime::StopIfRunning(bool force) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    DropLocalPlayback(true);
    // 重启前必须退出音频任务并停止 I2S DMA，不能被老化占用保护跳过。
    if (!force && (clients_ & static_cast<uint32_t>(AudioClient::AgingTest))) {
        ESP_LOGW(TAG, "operation=stop result=deferred reason=aging_test");
        return;
    }
    if (!running_) {
        if (force) {
            service_.Stop();
        }
        return;
    }
    service_.EnableVoiceCapture(false);
    service_.Stop();
    running_.store(false, std::memory_order_release);
    TaskExecutor::SetRetained(TaskDomain::Audio, false);
    ESP_LOGI(TAG, "service stopped");
}

void AudioRuntime::StopIfUnused() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (clients_.load() == 0) {
        StopIfRunning();
    }
}

bool AudioRuntime::HasWork() const {
    return clients_.load(std::memory_order_acquire) != 0 || running_.load(std::memory_order_acquire) ||
           release_pending_.load(std::memory_order_acquire) != 0 || release_queued_.load(std::memory_order_acquire);
}

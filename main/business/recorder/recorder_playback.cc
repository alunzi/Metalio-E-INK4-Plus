#include "recorder_playback.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include <sys/stat.h>

#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/storage/sd_access.h"
#include "business/app_store/app_audio_wav.h"
#include "infra/storage/sd_paths.h"
#include "infra/tasks/task_create.h"
#include "sysmgmt/audio/audio_runtime.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

namespace {

constexpr const char* kTag = "RecorderPlayback";
constexpr size_t kChunkSamples = 1600;  // 100ms @ 16kHz，兼顾停止响应延迟与 SD 读取次数
constexpr size_t kChunkBytes = kChunkSamples * sizeof(int16_t);
constexpr uint32_t kStackBytes = 12288;
constexpr uint32_t kBluetoothWaitMs = 2000;
constexpr int64_t kAcquireTimeoutUs = 1500000;
constexpr uint32_t kBytesPerMs = 32;  // 16000Hz × 2B / 1000ms

char s_owner_marker = 0;  // AudioRuntime 本地播放归属标记（地址须稳定）
void* const kOwner = &s_owner_marker;

std::atomic<bool> s_running{false};   // 后台播放任务存活
std::atomic<bool> s_active{false};    // 播放会话进行中
std::atomic<bool> s_stop{false};
std::atomic<uint32_t> s_position_ms{0};
std::atomic<uint32_t> s_duration_ms{0};
std::atomic<uint32_t> s_revision{0};

std::mutex s_mu;
std::string s_name;
std::string s_error;

struct PlayJob {
    std::string path;
    uint32_t data_offset = 0;
    uint32_t data_bytes = 0;
    uint32_t duration_ms = 0;
};

bool ReadAt(void* ctx, uint64_t offset, void* buffer, size_t bytes) {
    auto* file = static_cast<FILE*>(ctx);
    if (file == nullptr || buffer == nullptr) {
        return false;
    }
    if (fseek(file, static_cast<long>(offset), SEEK_SET) != 0) {
        return false;
    }
    return fread(buffer, 1, bytes, file) == bytes;
}

void StoreError(const std::string& msg) {
    std::lock_guard<std::mutex> lock(s_mu);
    s_error = msg;
}

void FinishWorker(const std::string& error) {
    if (!error.empty()) {
        StoreError(error);
    }
    {
        std::lock_guard<std::mutex> lock(s_mu);
        s_name.clear();
    }
    s_active.store(false, std::memory_order_release);
    s_running.store(false, std::memory_order_release);
    s_revision.fetch_add(1, std::memory_order_release);
}

void PlayWorker(void* arg) {
    std::unique_ptr<PlayJob> job(static_cast<PlayJob*>(arg));
    std::string error;
    auto fail = [&error](const char* msg) {
        if (error.empty()) {
            error = msg;
        }
    };

    // 播放期间禁止自动待机并保持功放供电。
    PowerNeedHold awake(PowerNeed::StandbyInhibit);
    PowerNeedHold playback_power(PowerNeed::LocalPlayback);

    FILE* file = nullptr;
    {
        SdAccessTransaction tx;
        if (tx) {
            file = fopen(job->path.c_str(), "rb");
        }
    }
    if (file == nullptr) {
        fail("录音文件不可用");
    }
    bool acquired = false;

    if (error.empty() && !s_stop.load()) {
        if (!BluetoothAudio_WaitModeReady(kBluetoothWaitMs, [] { return !s_stop.load(); })) {
            fail("音频暂不可用，请稍后再试");
        }
    }
    if (error.empty() && !s_stop.load()) {
        // 等待方可能超时返回，回调必须通过共享状态持有结果，不能捕获栈上变量。
        struct AcquireState {
            std::atomic<int> result{0};
            std::atomic<bool> abandoned{false};
        };
        auto state = std::make_shared<AcquireState>();
        const bool queued = TaskExecutor::Schedule(
            [state] {
                bool ok = false;
                try {
                    ok = AudioRuntime::GetInstance().AcquireLocalPlayback(kOwner, true);
                } catch (...) {
                    AudioRuntime::GetInstance().ReleaseLocalPlayback(kOwner);
                    ok = false;
                }
                state->result.store(ok ? 1 : -1);
                // 等待方已超时放弃时立刻释放刚拿到的所有权，避免音频独占被悬挂占用。
                if (ok && state->abandoned.load(std::memory_order_acquire)) {
                    AudioRuntime::GetInstance().ReleaseLocalPlayback(kOwner);
                    state->result.store(-1);
                }
            },
            TaskDomain::Audio);
        const int64_t deadline = esp_timer_get_time() + kAcquireTimeoutUs;
        while (queued && state->result.load() == 0 && !s_stop.load() && esp_timer_get_time() < deadline) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (state->result.load() == 0) {
            state->abandoned.store(true, std::memory_order_release);
        }
        acquired = queued && state->result.load() == 1 && !state->abandoned.load(std::memory_order_acquire);
        if (!acquired && !s_stop.load()) {
            fail("音频暂不可用，请稍后再试");
        }
    }

    if (acquired && error.empty() && !s_stop.load() && file != nullptr) {
        if (fseek(file, static_cast<long>(job->data_offset), SEEK_SET) != 0) {
            fail("录音文件读取失败");
        } else {
            std::vector<int16_t> pcm(kChunkSamples);
            uint64_t remaining = job->data_bytes;
            uint64_t played = 0;
            while (!s_stop.load(std::memory_order_acquire) && remaining >= sizeof(int16_t)) {
                const size_t want = static_cast<size_t>(std::min<uint64_t>(remaining, kChunkBytes));
                size_t got = fread(pcm.data(), 1, want, file);
                got &= ~static_cast<size_t>(1);
                if (got == 0) {
                    fail("录音文件读取失败");
                    break;
                }
                pcm.resize(got / sizeof(int16_t));
                // 阻塞写 I2S：按 DMA 节奏返回，因此循环天然实时；停止延迟约一个 chunk。
                if (!AudioRuntime::GetInstance().WriteLocalPlayback(kOwner, pcm)) {
                    fail("音频输出失败");
                    break;
                }
                pcm.resize(kChunkSamples);
                played += got;
                remaining -= got;
                s_position_ms.store(static_cast<uint32_t>(played / kBytesPerMs), std::memory_order_relaxed);
            }
        }
    }

    if (acquired) {
        AudioRuntime::GetInstance().ReleaseLocalPlayback(kOwner);
    }
    if (file != nullptr) {
        fclose(file);
        file = nullptr;
    }
    const bool stopped = s_stop.load(std::memory_order_acquire);
    if (!error.empty() && !stopped) {
        ESP_LOGW(kTag, "operation=play result=failed reason=%s", error.c_str());
    }
    FinishWorker(stopped ? std::string() : error);
    job.reset();
    vTaskDeleteWithCaps(nullptr);
}

}  // namespace

bool RecorderPlaybackStart(const std::string& name, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    auto fail_start = [error](const char* msg) {
        if (error != nullptr) {
            *error = msg;
        }
        return false;
    };
    if (name.empty()) {
        return fail_start("录音文件无效");
    }
    RecorderPlaybackStopAndWait(800);
    if (s_running.load(std::memory_order_acquire)) {
        return fail_start("正在停止上一次播放，请稍后重试");
    }

    const std::string path = std::string(SD_PATH_RECORDINGS) + "/" + name;
    bool opened = false;
    AppAudioWav wav;
    int rc = -1;
    {
        SdAccessTransaction tx;
        if (tx) {
            struct stat st{};
            uint64_t size = 0;
            if (stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                size = static_cast<uint64_t>(st.st_size);
            }
            FILE* file = (size > 44) ? fopen(path.c_str(), "rb") : nullptr;
            if (file != nullptr) {
                opened = true;
                // 解析 WAV 头会多次读卡，保持在事务内完成。
                rc = AppWavOpen(ReadAt, file, size, wav);
                fclose(file);
            }
        }
    }
    if (!opened) {
        return fail_start("录音文件不可用");
    }
    if (rc != XZ_APP_OK || wav.bytes == 0 || wav.offset > 0xFFFFFFFFull || wav.bytes > 0xFFFFFFFFull) {
        return fail_start("录音文件格式不支持");
    }

    auto job = std::unique_ptr<PlayJob>(new (std::nothrow) PlayJob{});
    if (!job) {
        return fail_start("内存不足");
    }
    job->path = path;
    job->data_offset = static_cast<uint32_t>(wav.offset);
    job->data_bytes = static_cast<uint32_t>(wav.bytes);
    job->duration_ms = static_cast<uint32_t>(wav.bytes / kBytesPerMs);

    {
        std::lock_guard<std::mutex> lock(s_mu);
        s_name = name;
        s_error.clear();
    }
    s_stop.store(false, std::memory_order_release);
    s_position_ms.store(0, std::memory_order_relaxed);
    s_duration_ms.store(job->duration_ms, std::memory_order_relaxed);
    s_active.store(true, std::memory_order_release);
    s_running.store(true, std::memory_order_release);
    s_revision.fetch_add(1, std::memory_order_release);

    if (FirmwareCreateTask(PlayWorker, "rec_play", kStackBytes, job.get(), configMAX_PRIORITIES - 3, nullptr,
                           tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        {
            std::lock_guard<std::mutex> lock(s_mu);
            s_name.clear();
        }
        s_active.store(false, std::memory_order_release);
        s_running.store(false, std::memory_order_release);
        s_revision.fetch_add(1, std::memory_order_release);
        return fail_start("启动播放失败");
    }
    job.release();
    s_revision.fetch_add(1, std::memory_order_release);
    return true;
}

void RecorderPlaybackStop() {
    if (!s_running.load(std::memory_order_acquire) && !s_active.load(std::memory_order_acquire)) {
        return;
    }
    s_stop.store(true, std::memory_order_release);
}

void RecorderPlaybackStopAndWait(uint32_t timeout_ms) {
    if (!s_running.load(std::memory_order_acquire) && !s_active.load(std::memory_order_acquire)) {
        return;
    }
    s_stop.store(true, std::memory_order_release);
    const int64_t deadline = esp_timer_get_time() + static_cast<int64_t>(timeout_ms) * 1000;
    while (s_running.load(std::memory_order_acquire) && esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void RecorderPlaybackGetInfo(RecorderPlaybackInfo& out) {
    out = RecorderPlaybackInfo{};
    out.active = s_active.load(std::memory_order_acquire);
    out.position_ms = s_position_ms.load(std::memory_order_relaxed);
    out.duration_ms = s_duration_ms.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(s_mu);
    out.name = s_name;
    out.error = s_error;
}

bool RecorderPlaybackTakeError(std::string& out) {
    std::lock_guard<std::mutex> lock(s_mu);
    if (s_error.empty()) {
        return false;
    }
    out = std::move(s_error);
    s_error.clear();
    return true;
}

uint32_t RecorderPlaybackRevision() {
    return s_revision.load(std::memory_order_acquire);
}

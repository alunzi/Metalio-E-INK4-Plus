#include "checklist_voice.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>

#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/board/board.h"
#include "business/app_store/app_audio_wav.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "infra/network/http/api_http.h"
#include "infra/tasks/task_create.h"
#include "sysmgmt/audio/audio_runtime.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/power/power_lifecycle.h"
#include "sysmgmt/tasks/task_executor.h"

namespace {

constexpr const char* kTag = "ChecklistVoice";
constexpr int kMaxSeconds = 8;                     // 单条待办最长语音（内存与体验折中）
constexpr size_t kMaxPcmBytes = 16000u * 2u * kMaxSeconds;
constexpr size_t kWavHeaderBytes = 44;
constexpr int64_t kMinDurationUs = 500 * 1000;     // 少于 0.5s 视为误触
constexpr int kHttpTimeoutMs = 40000;

struct VoiceRuntime {
    std::atomic<int> state{CHECKLIST_VOICE_IDLE};
    std::atomic<bool> stop{false};
    std::atomic<bool> cancel{false};
    std::mutex out_mu;
    bool out_ready = false;
    checklist_voice_outcome_t out{};
};

VoiceRuntime s_rt;

struct SessionResult {
    bool canceled = false;
    checklist_voice_outcome_t outcome{};
};

void SetOutcomeError(checklist_voice_outcome_t& out, const char* message) {
    out.ok = false;
    out.error[0] = '\0';
    if (message != nullptr) {
        strlcpy(out.error, message, sizeof(out.error));
    }
}

void CopyString(char* dst, size_t dst_size, const cJSON* item) {
    if (dst_size == 0) {
        return;
    }
    dst[0] = '\0';
    if (cJSON_IsString(item) && item->valuestring != nullptr) {
        strlcpy(dst, item->valuestring, dst_size);
    }
}

bool AcquireMicrophone() {
    std::atomic<int> result{0};
    const bool queued = TaskExecutor::Schedule(
        [&result] {
            try {
                result.store(AudioRuntime::GetInstance().AcquireLocalRecording(&s_rt) ? 1 : -1);
            } catch (...) {
                AudioRuntime::GetInstance().ReleaseLocalPlayback(&s_rt);
                result.store(-1);
            }
        },
        TaskDomain::Audio);
    if (!queued) {
        return false;
    }
    // 与 AppAudioRecorder 相同：等待音频域完成申请，期间允许用户松手取消。
    while (!result.load() && !s_rt.stop.load() && !s_rt.cancel.load()) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return result.load() == 1;
}

bool UploadWav(const uint8_t* wav, size_t wav_len, checklist_voice_outcome_t& out) {
    PowerNeedHold hold(PowerNeed::OtaDownload);
    if (!Board::GetInstance().EnsureNetworkReady()) {
        ESP_LOGW(kTag, "operation=upload stage=network_ready result=unavailable");
        SetOutcomeError(out, LangString_TASK_NET_NOT_READY);
        return false;
    }
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        SetOutcomeError(out, LangString_TASK_NO_NETWORK);
        return false;
    }
    const std::string url = ApiChecklistVoiceUrl();
    if (url.empty()) {
        SetOutcomeError(out, LangString_TASK_API_ERROR);
        return false;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        SetOutcomeError(out, LangString_TASK_CONN_FAIL);
        return false;
    }
    http->SetTimeout(kHttpTimeoutMs);
    ApiApplyCommonHeaders(http.get());
    http->SetHeader("Content-Type", "audio/wav");
    // 不调用 SetContent：POST 走 chunked，正文按 4KB 从 PSRAM 直发，避免大块内部 RAM 拷贝。
    if (!http->Open("POST", url)) {
        ESP_LOGW(kTag, "operation=upload stage=open error=%d", http->GetLastError());
        SetOutcomeError(out, LangString_TASK_REQUEST_FAIL);
        http->Close();
        return false;
    }
    bool write_ok = true;
    size_t sent = 0;
    while (sent < wav_len) {
        const size_t chunk = std::min<size_t>(4096, wav_len - sent);
        const int written = http->Write(reinterpret_cast<const char*>(wav + sent), chunk);
        if (written != static_cast<int>(chunk)) {
            write_ok = false;
            break;
        }
        sent += chunk;
    }
    if (write_ok && http->Write("", 0) != 0) {
        write_ok = false;
    }
    if (!write_ok) {
        ESP_LOGW(kTag, "operation=upload stage=write sent=%u/%u", static_cast<unsigned>(sent),
                 static_cast<unsigned>(wav_len));
        SetOutcomeError(out, LangString_TASK_REQUEST_FAIL);
        http->Close();
        return false;
    }
    const int status = http->GetStatusCode();
    const std::string body = http->ReadAll();
    http->Close();
    if (status < 200 || status >= 300) {
        ESP_LOGW(kTag, "operation=upload stage=response status=%d", status);
        SetOutcomeError(out, "网络异常，请重试");
        return false;
    }

    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> doc(cJSON_Parse(body.c_str()), cJSON_Delete);
    cJSON* root = doc.get();
    if (!cJSON_IsObject(root)) {
        ESP_LOGW(kTag, "operation=upload stage=parse result=invalid");
        SetOutcomeError(out, "服务返回异常");
        return false;
    }
    const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
    if (!cJSON_IsNumber(code) || code->valueint != 0) {
        const cJSON* msg = cJSON_GetObjectItemCaseSensitive(root, "msg");
        const char* text = cJSON_IsString(msg) && msg->valuestring != nullptr && msg->valuestring[0] != '\0'
                               ? msg->valuestring
                               : "没听清，请再说一次";
        ESP_LOGI(kTag, "operation=upload result=rejected msg=%s", text);
        SetOutcomeError(out, text);
        return false;
    }
    const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    const cJSON* item = cJSON_IsObject(data) ? cJSON_GetObjectItemCaseSensitive(data, "item") : nullptr;
    const cJSON* item_id = cJSON_IsObject(item) ? cJSON_GetObjectItemCaseSensitive(item, "id") : nullptr;
    if (!cJSON_IsObject(data) || !cJSON_IsObject(item) || !cJSON_IsString(item_id) || item_id->valuestring == nullptr) {
        ESP_LOGW(kTag, "operation=upload stage=parse result=missing_item");
        SetOutcomeError(out, "服务返回异常");
        return false;
    }
    out.ok = true;
    out.error[0] = '\0';
    CopyString(out.text, sizeof(out.text), cJSON_GetObjectItemCaseSensitive(data, "text"));
    CopyString(out.item_id, sizeof(out.item_id), item_id);
    CopyString(out.title, sizeof(out.title), cJSON_GetObjectItemCaseSensitive(item, "title"));
    CopyString(out.plan_date, sizeof(out.plan_date), cJSON_GetObjectItemCaseSensitive(item, "planDate"));
    CopyString(out.plan_time, sizeof(out.plan_time), cJSON_GetObjectItemCaseSensitive(item, "planTime"));
    ESP_LOGI(kTag, "operation=upload result=ok title=%s date=%s time=%s", out.title, out.plan_date, out.plan_time);
    return true;
}

SessionResult RunSession() {
    SessionResult session;
    uint8_t* pcm = static_cast<uint8_t*>(heap_caps_malloc(kMaxPcmBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (pcm == nullptr) {
        SetOutcomeError(session.outcome, LangString_COMMON_MEMORY_RETRY);
        return session;
    }
    uint8_t* wav = nullptr;
    bool acquired = false;
    size_t pcm_bytes = 0;
    std::vector<int16_t> frame;
    bool read_failed = false;

    if (!BluetoothAudio_WaitModeReady(kBluetoothAudioInitWaitMs, [] {
            return !s_rt.stop.load() && !s_rt.cancel.load() && !PowerLifecycleIsStandby();
        })) {
        if (s_rt.cancel.load()) {
            session.canceled = true;
        } else if (!s_rt.stop.load()) {
            SetOutcomeError(session.outcome, "音频暂不可用，请稍后再试");
        } else {
            SetOutcomeError(session.outcome, "说话时间太短，请按住再说");
        }
        heap_caps_free(pcm);
        return session;
    }
    if (s_rt.cancel.load()) {
        session.canceled = true;
        heap_caps_free(pcm);
        return session;
    }
    acquired = AcquireMicrophone();
    if (!acquired) {
        if (s_rt.cancel.load()) {
            session.canceled = true;
        } else if (!s_rt.stop.load()) {
            SetOutcomeError(session.outcome, "麦克风暂不可用，请稍后再试");
        } else {
            SetOutcomeError(session.outcome, "说话时间太短，请按住再说");
        }
        heap_caps_free(pcm);
        return session;
    }

    const int64_t started_us = esp_timer_get_time();
    while (!s_rt.stop.load() && !s_rt.cancel.load() && !PowerLifecycleIsStandby()) {
        if (esp_timer_get_time() - started_us >= static_cast<int64_t>(kMaxSeconds) * 1000000) {
            break;
        }
        if (!AudioRuntime::GetInstance().ReadLocalRecording(&s_rt, frame)) {
            read_failed = true;
            break;
        }
        if (frame.empty()) {
            continue;
        }
        const size_t bytes = frame.size() * sizeof(int16_t);
        if (pcm_bytes + bytes > kMaxPcmBytes) {
            break;
        }
        std::memcpy(pcm + pcm_bytes, frame.data(), bytes);
        pcm_bytes += bytes;
    }
    const int64_t elapsed_us = esp_timer_get_time() - started_us;
    AudioRuntime::GetInstance().ReleaseLocalPlayback(&s_rt);
    acquired = false;

    if (s_rt.cancel.load()) {
        session.canceled = true;
        heap_caps_free(pcm);
        return session;
    }
    if (pcm_bytes == 0 || elapsed_us < kMinDurationUs) {
        SetOutcomeError(session.outcome, read_failed && pcm_bytes == 0 ? "麦克风读取失败，请重试"
                                                                      : "说话时间太短，请按住再说");
        heap_caps_free(pcm);
        return session;
    }
    s_rt.state.store(CHECKLIST_VOICE_RECOGNIZING);

    const size_t wav_len = kWavHeaderBytes + pcm_bytes;
    wav = static_cast<uint8_t*>(heap_caps_malloc(wav_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (wav == nullptr) {
        SetOutcomeError(session.outcome, LangString_COMMON_MEMORY_RETRY);
        heap_caps_free(pcm);
        return session;
    }
    AppWavHeader(wav, static_cast<uint32_t>(pcm_bytes));
    std::memcpy(wav + kWavHeaderBytes, pcm, pcm_bytes);
    heap_caps_free(pcm);
    pcm = nullptr;

    UploadWav(wav, wav_len, session.outcome);
    if (s_rt.cancel.load()) {
        session.canceled = true;
    }
    heap_caps_free(wav);
    return session;
}

void VoiceWorker(void* /*arg*/) {
    SessionResult session;
    try {
        session = RunSession();
    } catch (const std::bad_alloc&) {
        SetOutcomeError(session.outcome, LangString_COMMON_MEMORY_RETRY);
    } catch (...) {
        ESP_LOGE(kTag, "operation=session result=exception");
        SetOutcomeError(session.outcome, "语音处理失败，请重试");
    }
    if (!session.canceled) {
        std::lock_guard<std::mutex> lock(s_rt.out_mu);
        s_rt.out = session.outcome;
        s_rt.out_ready = true;
    }
    s_rt.state.store(CHECKLIST_VOICE_IDLE);
    vTaskDeleteWithCaps(nullptr);
}

} // namespace

bool ChecklistVoiceStart() {
    int expected = CHECKLIST_VOICE_IDLE;
    if (!s_rt.state.compare_exchange_strong(expected, CHECKLIST_VOICE_CAPTURING)) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(s_rt.out_mu);
        s_rt.out_ready = false;
    }
    s_rt.stop.store(false);
    s_rt.cancel.store(false);
    if (FirmwareCreateTask(VoiceWorker, "cl_voice", 16384, nullptr, configMAX_PRIORITIES - 3, nullptr, tskNO_AFFINITY,
                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(kTag, "operation=start stage=task result=failed");
        s_rt.state.store(CHECKLIST_VOICE_IDLE);
        return false;
    }
    return true;
}

void ChecklistVoiceStop() {
    if (s_rt.state.load() == CHECKLIST_VOICE_CAPTURING) {
        s_rt.stop.store(true);
    }
}

void ChecklistVoiceCancel() {
    s_rt.cancel.store(true);
    s_rt.stop.store(true);
    // 采音尚未开始网络阶段时由工作线程清空；已进入识别阶段时结果会被丢弃。
}

checklist_voice_state_t ChecklistVoiceGetState() {
    return static_cast<checklist_voice_state_t>(s_rt.state.load());
}

bool ChecklistVoicePoll(checklist_voice_outcome_t* out) {
    if (out == nullptr) {
        return false;
    }
    std::lock_guard<std::mutex> lock(s_rt.out_mu);
    if (!s_rt.out_ready) {
        return false;
    }
    *out = s_rt.out;
    s_rt.out_ready = false;
    return true;
}

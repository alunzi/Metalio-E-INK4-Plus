#include "recorder_service.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <strings.h>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>

#include <cJSON.h>
#include <dirent.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_vfs_fat.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include <sys/stat.h>
#include <unistd.h>

#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/board/board.h"
#include "boards/common/storage/sd_access.h"
#include "business/app_store/app_audio_wav.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "infra/network/http/api_http.h"
#include "infra/storage/sd_file_commit.h"
#include "infra/storage/sd_paths.h"
#include "infra/tasks/task_create.h"
#include "sysmgmt/audio/audio_runtime.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/power/power_lifecycle.h"
#include "sysmgmt/tasks/task_executor.h"

namespace {

constexpr const char* kTag = "Recorder";
constexpr uint64_t kMinFreeBytes = 200ull * 1024 * 1024;
constexpr uint32_t kMaxRecordBytes = 4u * 3600u * 32000u;  // 4 小时（约 460MB）
constexpr size_t kUploadChunkDefault = 1024 * 1024;
constexpr size_t kHttpBufBytes = 4096;

// ------------------------------------------------------------------ 录音状态

std::atomic<int> s_phase{static_cast<int>(RecorderPhase::Idle)};
std::atomic<bool> s_stop{false};
std::atomic<bool> s_pause{false};
std::atomic<bool> s_discard{false};
std::atomic<uint32_t> s_duration_ms{0};
std::mutex s_aux_mu;
std::string s_error;
std::string s_finished;
std::string s_pending_name;
static char s_rt_owner_marker = 0;

// ------------------------------------------------------------------ 列表与索引

std::mutex s_mu;
std::vector<RecordingItem> s_items;
std::atomic<uint32_t> s_revision{0};
bool s_index_loaded = false;
std::vector<RecordingItem> s_index_entries;  // 从磁盘读入的历史状态

std::atomic<bool> s_upload_busy{false};
std::atomic<bool> s_poll_busy{false};

// ------------------------------------------------------------------ 边录边传（实时转写）

std::mutex s_live_info_mu;
RecorderLiveInfo s_live_info;
std::atomic<uint32_t> s_live_revision{0};

std::mutex s_live_ring_mu;
uint8_t* s_live_ring_buf = nullptr;
size_t s_live_ring_cap = 0;
size_t s_live_ring_head = 0;
size_t s_live_ring_tail = 0;
bool s_live_feed_done = false;
bool s_live_abort = false;
uint32_t s_live_session_id = 0;

std::mutex s_live_res_mu;
std::atomic<bool> s_live_done{true};
bool s_live_res_ok = false;
std::string s_live_res_task;

void LiveSessionStart(const std::string& name);
void LiveFeed(const uint8_t* data, size_t len);
void LiveFeedFinished();
void LiveAbort();
bool LiveWaitResult(std::string& task_id, uint32_t timeout_ms);
void LiveInfoReset();

void SetRecordError(const std::string& msg) {
    std::lock_guard<std::mutex> lock(s_aux_mu);
    s_error = msg;
}

bool EnsureDir(const char* path) {
    if (mkdir(path, 0755) == 0) {
        return true;
    }
    struct stat st{};
    return errno == EEXIST && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

std::string IndexPath() {
    return std::string(SD_PATH_RECORDINGS) + "/.recorder.json";
}

std::string CreatedFromName(const std::string& name) {
    // 20261230_1012.wav -> 2026-12-30 10:12
    if (name.size() >= 13 && name[8] == '_' && std::isdigit(static_cast<unsigned char>(name[0]))) {
        bool digits = true;
        for (size_t i = 0; i < 13; ++i) {
            if (i == 8) {
                continue;
            }
            if (!std::isdigit(static_cast<unsigned char>(name[i]))) {
                digits = false;
                break;
            }
        }
        if (digits) {
            return name.substr(0, 4) + "-" + name.substr(4, 2) + "-" + name.substr(6, 2) + " " + name.substr(9, 2) +
                   ":" + name.substr(11, 2);
        }
    }
    return "";
}

std::string CreatedFromStat(const std::string& path) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0) {
        return "";
    }
    struct tm tm_local{};
    if (localtime_r(&st.st_mtime, &tm_local) == nullptr || tm_local.tm_year + 1900 < 2020) {
        return "";
    }
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm_local);
    return buf;
}

void LoadIndexLocked() {
    if (s_index_loaded) {
        return;
    }
    s_index_loaded = true;
    FILE* file = fopen(IndexPath().c_str(), "rb");
    if (file == nullptr) {
        return;
    }
    std::string body;
    char buf[512];
    while (true) {
        const size_t n = fread(buf, 1, sizeof(buf), file);
        if (n == 0) {
            break;
        }
        body.append(buf, n);
        if (body.size() > 256 * 1024) {
            break;
        }
    }
    fclose(file);
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> doc(cJSON_Parse(body.c_str()), cJSON_Delete);
    const cJSON* root = doc.get();
    const cJSON* items = cJSON_GetObjectItemCaseSensitive(root, "items");
    if (!cJSON_IsArray(items)) {
        return;
    }
    const cJSON* it = nullptr;
    cJSON_ArrayForEach(it, items) {
        const cJSON* name = cJSON_GetObjectItemCaseSensitive(it, "name");
        if (!cJSON_IsString(name) || name->valuestring == nullptr || name->valuestring[0] == '\0') {
            continue;
        }
        RecordingItem item;
        item.name = name->valuestring;
        const cJSON* cloud = cJSON_GetObjectItemCaseSensitive(it, "cloud");
        item.cloud = static_cast<RecordingCloud>(cJSON_IsNumber(cloud) ? cloud->valueint : 0);
        const cJSON* task = cJSON_GetObjectItemCaseSensitive(it, "task_id");
        if (cJSON_IsString(task) && task->valuestring) {
            item.task_id = task->valuestring;
        }
        const cJSON* title = cJSON_GetObjectItemCaseSensitive(it, "minutes_title");
        if (cJSON_IsString(title) && title->valuestring) {
            item.minutes_title = title->valuestring;
        }
        const cJSON* summary = cJSON_GetObjectItemCaseSensitive(it, "summary");
        if (cJSON_IsString(summary) && summary->valuestring) {
            item.summary = summary->valuestring;
        }
        const cJSON* text = cJSON_GetObjectItemCaseSensitive(it, "minutes_text");
        if (cJSON_IsString(text) && text->valuestring) {
            item.minutes_text = text->valuestring;
        }
        const cJSON* err = cJSON_GetObjectItemCaseSensitive(it, "error");
        if (cJSON_IsString(err) && err->valuestring) {
            item.error = err->valuestring;
        }
        const cJSON* todos = cJSON_GetObjectItemCaseSensitive(it, "todos");
        item.todos = cJSON_IsNumber(todos) ? todos->valueint : 0;
        const cJSON* decisions = cJSON_GetObjectItemCaseSensitive(it, "decisions");
        item.decisions = cJSON_IsNumber(decisions) ? decisions->valueint : 0;
        s_index_entries.push_back(std::move(item));
    }
}

const RecordingItem* FindIndexEntryLocked(const std::string& name) {
    for (const auto& entry : s_index_entries) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

void PersistIndexLocked() {
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return;
    }
    cJSON* items = cJSON_AddArrayToObject(root, "items");
    for (const auto& item : s_items) {
        cJSON* obj = cJSON_CreateObject();
        if (obj == nullptr) {
            continue;
        }
        cJSON_AddStringToObject(obj, "name", item.name.c_str());
        cJSON_AddNumberToObject(obj, "cloud", static_cast<int>(item.cloud));
        if (!item.task_id.empty()) {
            cJSON_AddStringToObject(obj, "task_id", item.task_id.c_str());
        }
        if (!item.minutes_title.empty()) {
            cJSON_AddStringToObject(obj, "minutes_title", item.minutes_title.c_str());
        }
        if (!item.summary.empty()) {
            cJSON_AddStringToObject(obj, "summary", item.summary.c_str());
        }
        if (!item.minutes_text.empty()) {
            cJSON_AddStringToObject(obj, "minutes_text", item.minutes_text.c_str());
        }
        if (!item.error.empty()) {
            cJSON_AddStringToObject(obj, "error", item.error.c_str());
        }
        cJSON_AddNumberToObject(obj, "todos", item.todos);
        cJSON_AddNumberToObject(obj, "decisions", item.decisions);
        cJSON_AddItemToArray(items, obj);
    }
    char* printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (printed == nullptr) {
        return;
    }
    const std::string temp = std::string(SD_PATH_RECORDINGS) + "/.recorder.json.tmp";
    SdAccessTransaction tx;
    if (!tx) {
        cJSON_free(printed);
        ESP_LOGW(kTag, "operation=persist stage=access result=failed");
        return;
    }
    FILE* file = fopen(temp.c_str(), "wb");
    bool written = false;
    if (file != nullptr) {
        const size_t len = std::strlen(printed);
        written = fwrite(printed, 1, len, file) == len && fflush(file) == 0 && fsync(fileno(file)) == 0;
        if (fclose(file) != 0) {
            written = false;
        }
    } else {
        ESP_LOGW(kTag, "operation=persist stage=open result=failed errno=%d", errno);
    }
    cJSON_free(printed);
    if (!written) {
        unlink(temp.c_str());
        ESP_LOGW(kTag, "operation=persist stage=write result=failed");
        return;
    }
    // FatFs 的 rename 不会覆盖已存在的目标（返回 FR_EXIST），直接用 rename 会导致索引只在首次创建成功。
    // 这里走带备份回滚的原子替换，保证每次云端状态变化都能落盘。
    const SdCommitResult committed = SdCommitFile(temp, IndexPath(), true);
    if (committed != SdCommitResult::Ok) {
        unlink(temp.c_str());
        ESP_LOGW(kTag, "operation=persist stage=commit result=failed code=%d", static_cast<int>(committed));
    }
}

void RefreshListLocked() {
    LoadIndexLocked();
    if (!EnsureDir(SD_PATH_RECORDINGS)) {
        return;
    }
    DIR* dir = opendir(SD_PATH_RECORDINGS);
    if (dir == nullptr) {
        ESP_LOGW(kTag, "operation=list stage=opendir result=failed errno=%d", errno);
        return;
    }
    std::vector<RecordingItem> scanned;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        const char* name = ent->d_name;
        if (name[0] == '.' || name[0] == '\0') {
            continue;
        }
        const size_t len = std::strlen(name);
        if (len < 5 || strcasecmp(name + len - 4, ".wav") != 0) {
            continue;
        }
        const std::string path = std::string(SD_PATH_RECORDINGS) + "/" + name;
        struct stat st{};
        if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        RecordingItem item;
        item.name = name;
        item.size = static_cast<uint64_t>(st.st_size);
        item.duration_ms = item.size > 44 ? static_cast<uint32_t>((item.size - 44) / 32) : 0;
        const auto old = std::find_if(s_items.begin(), s_items.end(),
                                      [&](const RecordingItem& it) { return it.name == item.name; });
        if (old != s_items.end()) {
            const RecordingCloud cloud = old->cloud;
            const std::string task_id = old->task_id;
            const std::string title = old->minutes_title;
            const std::string summary = old->summary;
            const std::string text = old->minutes_text;
            const std::string error = old->error;
            const int todos = old->todos;
            const int decisions = old->decisions;
            const int progress = old->progress;
            item.cloud = cloud;
            item.task_id = task_id;
            item.minutes_title = title;
            item.summary = summary;
            item.minutes_text = text;
            item.error = error;
            item.todos = todos;
            item.decisions = decisions;
            item.progress = progress;
            item.created = old->created;
        } else if (const RecordingItem* stored = FindIndexEntryLocked(item.name)) {
            item.cloud = stored->cloud;
            item.task_id = stored->task_id;
            item.minutes_title = stored->minutes_title;
            item.summary = stored->summary;
            item.minutes_text = stored->minutes_text;
            item.error = stored->error;
            item.todos = stored->todos;
            item.decisions = stored->decisions;
        }
        if (item.created.empty()) {
            item.created = CreatedFromName(item.name);
        }
        if (item.created.empty()) {
            item.created = CreatedFromStat(path);
        }
        scanned.push_back(std::move(item));
    }
    closedir(dir);
    std::sort(scanned.begin(), scanned.end(),
              [](const RecordingItem& a, const RecordingItem& b) { return a.name > b.name; });
    s_items = std::move(scanned);
    PersistIndexLocked();
    s_revision.fetch_add(1, std::memory_order_release);
}

void UpdateItem(const std::string& name, const std::function<void(RecordingItem&)>& fn, bool persist) {
    std::lock_guard<std::mutex> lock(s_mu);
    for (auto& item : s_items) {
        if (item.name == name) {
            fn(item);
            if (persist) {
                PersistIndexLocked();
            }
            s_revision.fetch_add(1, std::memory_order_release);
            return;
        }
    }
}

// ------------------------------------------------------------------ 录音线程

void RecordWorker(void* /*arg*/) {
    PowerNeedHold awake(PowerNeed::StandbyInhibit);
    std::string name;
    {
        std::lock_guard<std::mutex> lock(s_aux_mu);
        name = s_pending_name;
    }
    const std::string temp = std::string(SD_PATH_RECORDER_TEMP) + "/recording.part";
    const std::string target = std::string(SD_PATH_RECORDINGS) + "/" + name;
    std::string error;
    uint32_t bytes = 0;
    FILE* file = nullptr;
    bool acquired = false;
    auto fail = [&error](const char* msg) {
        if (error.empty()) {
            error = msg;
        }
    };

    if (!BluetoothAudio_WaitModeReady(kBluetoothAudioInitWaitMs, [] { return !s_stop.load(); })) {
        if (!s_stop.load()) {
            fail("音频暂不可用，请稍后再试");
        }
    }
    if (error.empty() && !s_stop.load()) {
        std::atomic<int> result{0};
        const bool queued = TaskExecutor::Schedule(
            [&result] {
                try {
                    result.store(AudioRuntime::GetInstance().AcquireLocalRecording(&s_rt_owner_marker) ? 1 : -1);
                } catch (...) {
                    AudioRuntime::GetInstance().ReleaseLocalPlayback(&s_rt_owner_marker);
                    result.store(-1);
                }
            },
            TaskDomain::Audio);
        while (queued && !result.load() && !s_stop.load()) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        acquired = queued && result.load() == 1;
        if (!acquired && !s_stop.load()) {
            fail("麦克风暂不可用，请稍后再试");
        }
    }
    if (error.empty() && !s_stop.load()) {
        bool opened = false;
        {
            SdAccessTransaction tx;
            opened = tx && EnsureDir(SD_PATH_RECORDINGS) && EnsureDir(SD_PATH_RECORDER_TEMP);
            if (opened) {
                file = fopen(temp.c_str(), "wb");
                opened = file != nullptr;
            }
        }
        if (!opened) {
            fail("无法写入 SD 卡");
        } else {
            uint8_t header[44];
            AppWavHeader(header, 0);
            if (fwrite(header, 1, sizeof(header), file) != sizeof(header)) {
                fail("写入 SD 卡失败");
            }
        }
    }

    std::vector<int16_t> pcm;
    while (error.empty() && !s_stop.load() && !PowerLifecycleIsStandby()) {
        if (s_pause.load()) {
            s_phase.store(static_cast<int>(RecorderPhase::Paused));
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        s_phase.store(static_cast<int>(RecorderPhase::Recording));
        if (!AudioRuntime::GetInstance().ReadLocalRecording(&s_rt_owner_marker, pcm)) {
            fail("麦克风读取失败");
            break;
        }
        if (pcm.empty()) {
            continue;
        }
        const size_t nbytes = pcm.size() * sizeof(int16_t);
        if (bytes > kMaxRecordBytes - nbytes) {
            s_stop.store(true);
            break;
        }
        if (fwrite(pcm.data(), 1, nbytes, file) != nbytes) {
            fail("SD 卡写入失败，可能空间不足");
            break;
        }
        bytes += static_cast<uint32_t>(nbytes);
        s_duration_ms.store(bytes / 32);
        // 同时喂给流式上传线程（PSRAM 环形缓冲，满则放弃实时链路、停止后整文件上传）
        LiveFeed(reinterpret_cast<const uint8_t*>(pcm.data()), nbytes);
    }

    if (s_discard.load() || !error.empty() || bytes == 0) {
        LiveAbort();
    } else {
        LiveFeedFinished();
    }

    s_phase.store(static_cast<int>(RecorderPhase::Saving));
    if (acquired) {
        AudioRuntime::GetInstance().ReleaseLocalPlayback(&s_rt_owner_marker);
        acquired = false;
    }
    const bool discard = s_discard.load();
    if (file != nullptr) {
        if (error.empty() && bytes > 0 && !discard) {
            uint8_t header[44];
            AppWavHeader(header, bytes);
            if (fseek(file, 0, SEEK_SET) != 0 || fwrite(header, 1, sizeof(header), file) != sizeof(header) ||
                fflush(file) != 0 || fsync(fileno(file)) != 0) {
                fail("保存录音失败");
            }
        }
        if (fclose(file) != 0 && error.empty()) {
            fail("保存录音失败");
        }
        file = nullptr;
    }
    if (error.empty() && !discard && bytes > 0) {
        bool committed = false;
        {
            SdAccessTransaction tx;
            if (tx) {
                committed = SdCommitFile(temp, target, true) == SdCommitResult::Ok;
            }
        }
        if (!committed) {
            fail("保存录音失败");
        }
    }
    if (error.size() || discard || bytes == 0) {
        {
            SdAccessTransaction tx;
            unlink(temp.c_str());
        }
        if (error.empty() && bytes == 0 && !discard) {
            fail("没有录到声音");
        }
    }

    const bool saved = error.empty() && !discard && bytes > 0;
    std::string live_task;
    bool live_ok = false;
    if (saved) {
        // 等流式上传收尾（尾片 + complete）；超过超时则走本地待上传兜底
        live_ok = LiveWaitResult(live_task, 25000);
    }
    {
        std::lock_guard<std::mutex> lock(s_aux_mu);
        s_error = saved || discard ? "" : (error.empty() ? "录音未保存" : error);
        if (saved) {
            s_finished = name;
        } else {
            s_finished.clear();
        }
    }
    if (saved) {
        std::lock_guard<std::mutex> lock(s_mu);
        RecordingItem item;
        item.name = name;
        item.created = CreatedFromName(name);
        item.size = static_cast<uint64_t>(bytes) + 44;
        item.duration_ms = bytes / 32;
        item.cloud = live_ok ? RecordingCloud::Transcribing : RecordingCloud::Local;
        if (live_ok) {
            item.task_id = live_task;
            item.progress = 100;
        }
        s_items.insert(s_items.begin(), item);
        ESP_LOGI(kTag, "operation=capture result=saved name=%s live=%s task=%s", name.c_str(),
                 live_ok ? "ok" : "fallback", live_task.c_str());
        PersistIndexLocked();
        s_revision.fetch_add(1, std::memory_order_release);
    }
    s_phase.store(static_cast<int>(RecorderPhase::Idle));
    vTaskDeleteWithCaps(nullptr);
}

} // namespace

// ------------------------------------------------------------------ 公共 API：录音控制

bool RecorderStart() {
    int expected = static_cast<int>(RecorderPhase::Idle);
    if (!s_phase.compare_exchange_strong(expected, static_cast<int>(RecorderPhase::Recording))) {
        SetRecordError("请先结束当前录音");
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(s_aux_mu);
        s_error.clear();
        s_finished.clear();
    }
    s_stop.store(false);
    s_pause.store(false);
    s_discard.store(false);
    s_duration_ms.store(0);

    auto fail_start = [](const char* msg) {
        SetRecordError(msg);
        s_phase.store(static_cast<int>(RecorderPhase::Idle));
        return false;
    };

    SdAccessTransaction tx;
    if (!tx) {
        return fail_start("SD 卡不可用，请检查存储卡");
    }
    uint64_t total = 0, free_bytes = 0;
    if (esp_vfs_fat_info(SD_MOUNT_POINT, &total, &free_bytes) != ESP_OK) {
        return fail_start("SD 卡不可用，请检查存储卡");
    }
    if (free_bytes < kMinFreeBytes) {
        return fail_start("SD 卡空间不足（至少需要 200 MB）");
    }
    if (!EnsureDir(SD_PATH_RECORDINGS) || !EnsureDir(SD_PATH_RECORDER_TEMP)) {
        return fail_start("录音目录创建失败");
    }

    time_t now = time(nullptr);
    struct tm tm_now{};
    if (localtime_r(&now, &tm_now) == nullptr) {
        return fail_start("系统时间不可用");
    }
    char base[32];
    strftime(base, sizeof(base), "%Y%m%d_%H%M", &tm_now);
    std::string name;
    bool found = false;
    for (int i = 0; i < 100 && !found; ++i) {
        const std::string candidate = std::string(base) + (i == 0 ? "" : "_" + std::to_string(i + 1)) + ".wav";
        struct stat st{};
        const std::string path = std::string(SD_PATH_RECORDINGS) + "/" + candidate;
        if (stat(path.c_str(), &st) != 0 && errno == ENOENT) {
            name = candidate;
            found = true;
        }
    }
    if (!found) {
        return fail_start("录音文件过多，请先清理");
    }
    {
        std::lock_guard<std::mutex> lock(s_aux_mu);
        s_pending_name = name;
    }
    LiveSessionStart(name);
    if (FirmwareCreateTask(RecordWorker, "rec_capture", 16384, nullptr, configMAX_PRIORITIES - 3, nullptr,
                           tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        LiveAbort();
        return fail_start("启动录音失败");
    }
    return true;
}

void RecorderPause(bool paused) {
    const int phase = s_phase.load();
    if (phase != static_cast<int>(RecorderPhase::Recording) && phase != static_cast<int>(RecorderPhase::Paused)) {
        return;
    }
    s_pause.store(paused);
    s_phase.store(static_cast<int>(paused ? RecorderPhase::Paused : RecorderPhase::Recording));
}

void RecorderStop(bool discard) {
    const int phase = s_phase.load();
    if (phase != static_cast<int>(RecorderPhase::Recording) && phase != static_cast<int>(RecorderPhase::Paused)) {
        return;
    }
    if (discard) {
        s_discard.store(true);
    }
    s_stop.store(true);
}

RecorderPhase RecorderGetPhase() {
    return static_cast<RecorderPhase>(s_phase.load());
}

uint32_t RecorderGetDurationMs() {
    return s_duration_ms.load();
}

const char* RecorderGetError() {
    static thread_local char buf[80];
    std::lock_guard<std::mutex> lock(s_aux_mu);
    strlcpy(buf, s_error.c_str(), sizeof(buf));
    return buf;
}

bool RecorderTakeFinishedName(std::string& out) {
    std::lock_guard<std::mutex> lock(s_aux_mu);
    if (s_finished.empty()) {
        return false;
    }
    out = std::move(s_finished);
    s_finished.clear();
    return true;
}

bool RecorderRecordingBusy() {
    return s_phase.load() != static_cast<int>(RecorderPhase::Idle);
}

// ------------------------------------------------------------------ 列表与云端状态

void RecorderRefreshList() {
    SdAccessTransaction tx;
    if (!tx) {
        return;
    }
    std::lock_guard<std::mutex> lock(s_mu);
    RefreshListLocked();
}

void RecorderGetItems(std::vector<RecordingItem>& out) {
    std::lock_guard<std::mutex> lock(s_mu);
    out = s_items;
}

uint32_t RecorderListRevision() {
    return s_revision.load(std::memory_order_acquire);
}

bool RecorderFindItem(const std::string& name, RecordingItem& out) {
    std::lock_guard<std::mutex> lock(s_mu);
    for (const auto& item : s_items) {
        if (item.name == name) {
            out = item;
            return true;
        }
    }
    return false;
}

uint64_t RecorderFreeBytes() {
    SdAccessTransaction tx;
    if (!tx) {
        return 0;
    }
    uint64_t total = 0, free_bytes = 0;
    if (esp_vfs_fat_info(SD_MOUNT_POINT, &total, &free_bytes) != ESP_OK) {
        return 0;
    }
    return free_bytes;
}

bool RecorderDelete(const std::string& name) {
    if (name.empty()) {
        return false;
    }
    if (s_upload_busy.load()) {
        // 本文件正在上传时不允许删除，避免 worker 读写悬空
        bool uploading_this = false;
        {
            std::lock_guard<std::mutex> lock(s_mu);
            for (const auto& item : s_items) {
                if (item.name == name && item.cloud == RecordingCloud::Uploading) {
                    uploading_this = true;
                }
            }
        }
        if (uploading_this) {
            return false;
        }
    }
    const std::string path = std::string(SD_PATH_RECORDINGS) + "/" + name;
    SdAccessTransaction tx;
    if (!tx) {
        return false;
    }
    if (unlink(path.c_str()) != 0 && errno != ENOENT) {
        ESP_LOGW(kTag, "operation=delete stage=unlink result=failed errno=%d", errno);
        return false;
    }
    std::lock_guard<std::mutex> lock(s_mu);
    s_items.erase(std::remove_if(s_items.begin(), s_items.end(),
                                 [&](const RecordingItem& it) { return it.name == name; }),
                  s_items.end());
    PersistIndexLocked();
    s_revision.fetch_add(1, std::memory_order_release);
    return true;
}

bool RecorderUploadBusy() {
    return s_upload_busy.load();
}

uint32_t RecorderLiveRevision() {
    return s_live_revision.load(std::memory_order_acquire);
}

void RecorderGetLiveInfo(RecorderLiveInfo& out) {
    std::lock_guard<std::mutex> lock(s_live_info_mu);
    out = s_live_info;
}

namespace {

// 通过可选的 JSON 正文发送请求；返回值表示 HTTP 2xx。
bool HttpRequest(const char* method, const std::string& url, const std::string* json_body, std::string& response,
                 int timeout_ms, const char* content_type = nullptr) {
    response.clear();
    if (url.empty()) {
        return false;
    }
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        return false;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        return false;
    }
    http->SetTimeout(timeout_ms);
    if (content_type != nullptr) {
        ApiApplyCommonHeaders(http.get());
        http->SetHeader("Content-Type", content_type);
    } else {
        ApiApplyJsonHeaders(http.get());
    }
    if (json_body != nullptr) {
        http->SetContent(std::string(*json_body));
    } else if (std::strcmp(method, "POST") == 0 || std::strcmp(method, "PUT") == 0) {
        http->SetContent(std::string());
    }
    if (!http->Open(method, url)) {
        http->Close();
        return false;
    }
    const int status = http->GetStatusCode();
    response = http->ReadAll();
    http->Close();
    return status >= 200 && status < 300;
}

std::string JsonStringField(const cJSON* obj, const char* key) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(item) && item->valuestring != nullptr) {
        return item->valuestring;
    }
    return "";
}

std::string TrimUtf8Bytes(const std::string& text, size_t max_bytes) {
    if (text.size() <= max_bytes) {
        return text;
    }
    size_t len = max_bytes;
    while (len > 0 && (static_cast<unsigned char>(text[len]) & 0xC0) == 0x80) {
        --len;
    }
    return text.substr(0, len);
}

void ExtractDocument(const cJSON* data, RecordingItem& item) {
    std::string title = JsonStringField(data, "title");
    if (!title.empty()) {
        item.minutes_title = title;
    }
    const cJSON* blocks = cJSON_GetObjectItemCaseSensitive(data, "blocks");
    std::string body;
    std::string summary;
    std::string section;
    int todos = 0;
    int decisions = 0;
    if (cJSON_IsArray(blocks)) {
        const cJSON* block = nullptr;
        cJSON_ArrayForEach(block, blocks) {
            const std::string type = JsonStringField(block, "type");
            if (type == "heading") {
                const std::string text = JsonStringField(block, "text");
                if (text.empty()) {
                    continue;
                }
                section = text;
                body += "\n";
                body += text;
                body += "\n";
            } else if (type == "paragraph") {
                const std::string text = JsonStringField(block, "text");
                if (text.empty()) {
                    continue;
                }
                if (summary.empty()) {
                    summary = text;
                }
                body += text;
                body += "\n";
            } else if (type == "bullets" || type == "numbered") {
                const cJSON* items = cJSON_GetObjectItemCaseSensitive(block, "items");
                int count = 0;
                if (cJSON_IsArray(items)) {
                    const cJSON* entry = nullptr;
                    cJSON_ArrayForEach(entry, items) {
                        if (!cJSON_IsString(entry) || entry->valuestring == nullptr) {
                            continue;
                        }
                        ++count;
                        body += "• ";
                        body += entry->valuestring;
                        body += "\n";
                    }
                }
                if (section == "待办事项") {
                    todos = count;
                } else if (section == "结论与决议") {
                    decisions = count;
                }
            }
        }
    }
    if (title.empty()) {
        title = "会议纪要";
        item.minutes_title = title;
    }
    if (summary.empty()) {
        summary = body.empty() ? title : TrimUtf8Bytes(body, 120);
    }
    item.summary = TrimUtf8Bytes(summary, 140);
    item.todos = todos;
    item.decisions = decisions;
    std::string full = title + "\n" + body;
    item.minutes_text = full;
}


// ------------------------------------------------------------------ 边录边传实现

constexpr size_t kLiveRingBytes = 512 * 1024;   // 约 16 秒音频缓冲
constexpr size_t kLiveSendChunk = 128 * 1024;   // 每次 PUT 约 4 秒 PCM
constexpr uint32_t kLivePutTimeoutMs = 20000;

struct LiveWorkerArg {
    uint32_t session = 0;
    std::string name;
};

void LiveWorker(void* argp);

void LiveSetInfo(const std::function<void(RecorderLiveInfo&)>& fn) {
    {
        std::lock_guard<std::mutex> lock(s_live_info_mu);
        fn(s_live_info);
    }
    s_live_revision.fetch_add(1, std::memory_order_release);
}

void LiveInfoReset() {
    LiveSetInfo([](RecorderLiveInfo& info) { info = RecorderLiveInfo{}; });
}

void LiveSessionStart(const std::string& name) {
    uint32_t sid = 0;
    bool ready = false;
    {
        std::lock_guard<std::mutex> lock(s_live_ring_mu);
        if (s_live_ring_buf != nullptr) {
            heap_caps_free(s_live_ring_buf);
            s_live_ring_buf = nullptr;
        }
        s_live_ring_cap = 0;
        s_live_ring_head = 0;
        s_live_ring_tail = 0;
        s_live_feed_done = false;
        s_live_abort = false;
        sid = ++s_live_session_id;
        uint8_t* buf = static_cast<uint8_t*>(heap_caps_malloc(kLiveRingBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (buf != nullptr) {
            s_live_ring_buf = buf;
            s_live_ring_cap = kLiveRingBytes;
            ready = true;
        }
        s_live_done.store(!ready, std::memory_order_release);
    }
    LiveInfoReset();
    {
        std::lock_guard<std::mutex> lock(s_live_res_mu);
        s_live_res_ok = false;
        s_live_res_task.clear();
    }
    if (!ready) {
        LiveSetInfo([](RecorderLiveInfo& info) { info.failed = true; });
        return;
    }
    auto* arg = new (std::nothrow) LiveWorkerArg{sid, name};
    if (arg == nullptr ||
        FirmwareCreateTask(LiveWorker, "rec_live", 16384, arg, configMAX_PRIORITIES - 3, nullptr, tskNO_AFFINITY,
                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        delete arg;
        std::lock_guard<std::mutex> lock(s_live_ring_mu);
        if (s_live_session_id == sid && s_live_ring_buf != nullptr) {
            heap_caps_free(s_live_ring_buf);
            s_live_ring_buf = nullptr;
            s_live_ring_cap = 0;
        }
        s_live_done.store(true, std::memory_order_release);
        LiveSetInfo([](RecorderLiveInfo& info) { info.failed = true; });
    }
}

void LiveFeed(const uint8_t* data, size_t len) {
    if (data == nullptr || len == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(s_live_ring_mu);
    if (s_live_ring_buf == nullptr || s_live_abort || s_live_feed_done) {
        return;
    }
    const size_t used = s_live_ring_head - s_live_ring_tail;
    if (len > s_live_ring_cap - used) {
        // 缓冲满（网络长时间跟不上）：放弃实时链路，停止后整文件上传兜底
        s_live_abort = true;
        ESP_LOGW(kTag, "operation=live stage=feed result=overflow");
        return;
    }
    while (len > 0) {
        const size_t pos = s_live_ring_head % s_live_ring_cap;
        const size_t n = std::min(len, s_live_ring_cap - pos);
        std::memcpy(s_live_ring_buf + pos, data, n);
        s_live_ring_head += n;
        data += n;
        len -= n;
    }
}

void LiveFeedFinished() {
    std::lock_guard<std::mutex> lock(s_live_ring_mu);
    s_live_feed_done = true;
}

void LiveAbort() {
    std::lock_guard<std::mutex> lock(s_live_ring_mu);
    s_live_abort = true;
    s_live_feed_done = true;
}

bool LiveWaitResult(std::string& task_id, uint32_t timeout_ms) {
    const int64_t start = esp_timer_get_time();
    while (!s_live_done.load(std::memory_order_acquire)) {
        if (esp_timer_get_time() - start > static_cast<int64_t>(timeout_ms) * 1000) {
            ESP_LOGW(kTag, "operation=live stage=wait result=timeout");
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    std::lock_guard<std::mutex> lock(s_live_res_mu);
    task_id = s_live_res_task;
    return s_live_res_ok;
}

bool LiveParseUploadId(const std::string& response, std::string& upload_id) {
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> doc(cJSON_Parse(response.c_str()), cJSON_Delete);
    const cJSON* root = doc.get();
    const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
    const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (!cJSON_IsNumber(code) || code->valueint != 0 || !cJSON_IsObject(data)) {
        return false;
    }
    upload_id = JsonStringField(data, "upload_id");
    return !upload_id.empty();
}

bool LivePutChunk(const std::string& upload_id, uint64_t offset, const char* data, size_t len,
                  std::string& response) {
    response.clear();
    const std::string url = ApiFilesUploadChunkUrl(upload_id, offset);
    if (url.empty()) {
        return false;
    }
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        return false;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        return false;
    }
    http->SetTimeout(kLivePutTimeoutMs);
    ApiApplyCommonHeaders(http.get());
    http->SetHeader("Content-Type", "application/octet-stream");
    if (!http->Open("PUT", url)) {
        http->Close();
        return false;
    }
    size_t sent = 0;
    bool write_ok = true;
    while (sent < len) {
        const size_t want = std::min<size_t>(kHttpBufBytes, len - sent);
        if (http->Write(data + sent, want) != static_cast<int>(want)) {
            write_ok = false;
            break;
        }
        sent += want;
    }
    if (write_ok && http->Write("", 0) != 0) {
        write_ok = false;
    }
    if (!write_ok) {
        http->Close();
        return false;
    }
    const int status = http->GetStatusCode();
    response = http->ReadAll();
    http->Close();
    return status >= 200 && status < 300;
}

void LiveApplyStatus(const std::string& response, uint64_t uploaded) {
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> doc(cJSON_Parse(response.c_str()), cJSON_Delete);
    const cJSON* root = doc.get();
    const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    const cJSON* live_obj = cJSON_IsObject(data) ? cJSON_GetObjectItemCaseSensitive(data, "live") : nullptr;
    LiveSetInfo([&](RecorderLiveInfo& info) {
        info.active = true;
        info.failed = false;
        info.uploaded_bytes = static_cast<uint32_t>(uploaded);
        if (cJSON_IsObject(live_obj)) {
            const cJSON* chars = cJSON_GetObjectItemCaseSensitive(live_obj, "chars");
            const cJSON* processed = cJSON_GetObjectItemCaseSensitive(live_obj, "processed_ms");
            const cJSON* tail = cJSON_GetObjectItemCaseSensitive(live_obj, "tail");
            if (cJSON_IsNumber(chars) && chars->valueint >= 0) {
                info.transcript_chars = static_cast<uint32_t>(chars->valueint);
            }
            if (cJSON_IsNumber(processed) && processed->valueint >= 0) {
                info.processed_ms = static_cast<uint32_t>(processed->valueint);
            }
            if (cJSON_IsString(tail) && tail->valuestring != nullptr && tail->valuestring[0] != '\0') {
                info.tail = tail->valuestring;
            }
        }
    });
}

void LiveWorker(void* argp) {
    std::unique_ptr<LiveWorkerArg> arg(static_cast<LiveWorkerArg*>(argp));
    PowerNeedHold hold(PowerNeed::OtaDownload);
    const uint32_t sid = arg->session;
    const std::string name = arg->name;
    char* sendbuf = static_cast<char*>(heap_caps_malloc(kLiveSendChunk, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    std::string upload_id;
    uint64_t offset = 0;
    std::string task_id;
    bool success = false;

    auto finish = [&](bool ok, bool cleanup_remote) {
        if (cleanup_remote && !upload_id.empty()) {
            std::string ignore;
            HttpRequest("DELETE", ApiFilesUploadSessionUrl(upload_id), nullptr, ignore, 3000);
        }
        bool same = false;
        {
            std::lock_guard<std::mutex> lock(s_live_ring_mu);
            same = s_live_session_id == sid;
            if (same) {
                if (s_live_ring_buf != nullptr) {
                    heap_caps_free(s_live_ring_buf);
                    s_live_ring_buf = nullptr;
                }
                s_live_ring_cap = 0;
                s_live_ring_head = 0;
                s_live_ring_tail = 0;
                {
                    std::lock_guard<std::mutex> rlock(s_live_res_mu);
                    s_live_res_ok = ok;
                    s_live_res_task = task_id;
                }
                LiveSetInfo([&](RecorderLiveInfo& info) {
                    info.active = false;
                    info.failed = !ok;
                    if (ok) {
                        info.uploaded_bytes = static_cast<uint32_t>(offset);
                    }
                });
                s_live_done.store(true, std::memory_order_release);
            }
        }
        if (sendbuf != nullptr) {
            heap_caps_free(sendbuf);
        }
        if (same) {
            ESP_LOGI(kTag, "operation=live result=%s name=%s uploaded=%llu task=%s", ok ? "ok" : "failed", name.c_str(),
                     static_cast<unsigned long long>(offset), task_id.c_str());
        }
        vTaskDeleteWithCaps(nullptr);
    };

    if (sendbuf == nullptr) {
        finish(false, false);
        return;
    }

    auto check_state = [&](bool& aborted, bool& done, size_t& avail) {
        std::lock_guard<std::mutex> lock(s_live_ring_mu);
        aborted = s_live_session_id != sid || s_live_abort;
        done = s_live_feed_done;
        avail = (s_live_session_id == sid && s_live_ring_buf != nullptr) ? (s_live_ring_head - s_live_ring_tail) : 0;
    };

    // 1) 等待网络并建立流式会话（录音中掉线会在本地继续，停止后整文件上传兜底）
    while (upload_id.empty()) {
        bool aborted = false, done = false;
        size_t avail = 0;
        check_state(aborted, done, avail);
        if (aborted || done) {
            finish(false, false);
            return;
        }
        if (!Board::GetInstance().IsNetworkReady()) {
            vTaskDelay(pdMS_TO_TICKS(400));
            continue;
        }
        cJSON* req = cJSON_CreateObject();
        if (req == nullptr) {
            finish(false, false);
            return;
        }
        cJSON_AddStringToObject(req, "kind", "recording");
        cJSON_AddStringToObject(req, "name", name.c_str());
        cJSON_AddNumberToObject(req, "size", 0);
        cJSON_AddStringToObject(req, "stream", "pcm16");
        cJSON_AddNumberToObject(req, "duration_ms", 0);
        char* printed = cJSON_PrintUnformatted(req);
        cJSON_Delete(req);
        if (printed == nullptr) {
            finish(false, false);
            return;
        }
        std::string body = printed;
        cJSON_free(printed);
        std::string response;
        if (!HttpRequest("POST", ApiFilesUploadInitUrl(), &body, response, 5000) ||
            !LiveParseUploadId(response, upload_id)) {
            ESP_LOGW(kTag, "operation=live stage=init result=failed retry");
            upload_id.clear();
            // 分段等待，停止录音时能尽快退出重试
            for (int i = 0; i < 15; ++i) {
                bool aborted = false, done = false;
                size_t avail = 0;
                check_state(aborted, done, avail);
                if (aborted || done) {
                    finish(false, false);
                    return;
                }
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            continue;
        }
        LiveSetInfo([&](RecorderLiveInfo& info) {
            info.active = true;
            info.failed = false;
            info.transcript_chars = 0;
            info.processed_ms = 0;
            info.uploaded_bytes = 0;
            info.tail.clear();
        });
        ESP_LOGI(kTag, "operation=live stage=init result=ok upload=%s", upload_id.c_str());
    }

    // 2) 边录边传：音频积累到一块即上传，服务端在后台做分窗转写
    while (true) {
        bool aborted = false, done = false;
        size_t avail = 0;
        check_state(aborted, done, avail);
        if (aborted) {
            finish(false, true);
            return;
        }
        if (avail == 0 && done) {
            break;
        }
        if (avail < kLiveSendChunk && !done) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        const size_t want = std::min(avail, kLiveSendChunk);
        size_t got = 0;
        {
            std::lock_guard<std::mutex> lock(s_live_ring_mu);
            if (s_live_session_id != sid || s_live_ring_buf == nullptr || s_live_abort) {
                aborted = true;
            } else {
                got = std::min(want, s_live_ring_head - s_live_ring_tail);
                const size_t pos = s_live_ring_tail % s_live_ring_cap;
                const size_t first = std::min(got, s_live_ring_cap - pos);
                std::memcpy(sendbuf, s_live_ring_buf + pos, first);
                if (got > first) {
                    std::memcpy(sendbuf + first, s_live_ring_buf, got - first);
                }
                s_live_ring_tail += got;
            }
        }
        if (aborted) {
            finish(false, true);
            return;
        }
        if (got == 0) {
            break;
        }
        std::string response;
        if (!LivePutChunk(upload_id, offset, sendbuf, got, response)) {
            ESP_LOGW(kTag, "operation=live stage=put result=failed offset=%llu",
                     static_cast<unsigned long long>(offset));
            finish(false, true);
            return;
        }
        offset += got;
        LiveApplyStatus(response, offset);
    }

    if (offset == 0 || s_discard.load()) {
        finish(false, true);
        return;
    }

    // 3) 收尾：服务端把 PCM 封装成 WAV 并创建转写任务
    std::string response;
    const std::string complete_body = "{\"mime\":\"audio/wav\"}";
    if (!HttpRequest("POST", ApiFilesUploadCompleteUrl(upload_id), &complete_body, response, 30000)) {
        ESP_LOGW(kTag, "operation=live stage=complete result=failed");
        finish(false, false);
        return;
    }
    {
        const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> doc(cJSON_Parse(response.c_str()), cJSON_Delete);
        const cJSON* root = doc.get();
        const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
        const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
        if (cJSON_IsNumber(code) && code->valueint == 0 && cJSON_IsObject(data)) {
            task_id = JsonStringField(data, "task_id");
            success = !task_id.empty();
        }
    }
    if (!success) {
        finish(false, false);
        return;
    }
    finish(true, false);
}

struct UploadArg {
    std::string name;
};

struct PollEntry {
    std::string name;
    std::string task_id;
};

struct PollArg {
    std::vector<PollEntry> entries;
};

void UploadMain(const std::string& name) {
    auto finish = [&](bool /*ok*/, const std::string& error_msg) {
        UpdateItem(
            name,
            [&](RecordingItem& it) {
                it.cloud = RecordingCloud::Failed;
                it.progress = 0;
                it.error = error_msg.empty() ? "上传失败，请重试" : error_msg;
            },
            true);
    };

    PowerNeedHold hold(PowerNeed::OtaDownload);
    if (!Board::GetInstance().EnsureNetworkReady()) {
        finish(false, LangString_TASK_NET_NOT_READY);
        return;
    }
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        finish(false, LangString_TASK_NO_NETWORK);
        return;
    }
    const std::string path = std::string(SD_PATH_RECORDINGS) + "/" + name;
    FILE* file = nullptr;
    uint64_t size = 0;
    uint32_t duration_ms = 0;
    {
        SdAccessTransaction tx;
        if (tx) {
            struct stat st{};
            if (stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                size = static_cast<uint64_t>(st.st_size);
            }
            file = fopen(path.c_str(), "rb");
        }
    }
    {
        std::lock_guard<std::mutex> lock(s_mu);
        for (const auto& item : s_items) {
            if (item.name == name) {
                duration_ms = item.duration_ms;
                break;
            }
        }
    }
    if (file == nullptr || size <= 44) {
        if (file != nullptr) {
            fclose(file);
        }
        finish(false, "录音文件不可用");
        return;
    }

    // 1) 初始化上传会话
    cJSON* req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "kind", "recording");
    cJSON_AddStringToObject(req, "name", name.c_str());
    cJSON_AddNumberToObject(req, "size", static_cast<double>(size));
    cJSON_AddNumberToObject(req, "duration_ms", duration_ms);
    char* printed = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    if (printed == nullptr) {
        fclose(file);
        finish(false, LangString_COMMON_MEMORY_RETRY);
        return;
    }
    std::string body = printed;
    cJSON_free(printed);
    std::string response;
    if (!HttpRequest("POST", ApiFilesUploadInitUrl(), &body, response, 15000)) {
        fclose(file);
        finish(false, "连接服务器失败，请检查网络");
        return;
    }
    std::string upload_id;
    size_t chunk_size = kUploadChunkDefault;
    {
        const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> doc(cJSON_Parse(response.c_str()), cJSON_Delete);
        const cJSON* root = doc.get();
        const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
        const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
        if (!cJSON_IsNumber(code) || code->valueint != 0 || !cJSON_IsObject(data)) {
            fclose(file);
            finish(false, "服务器拒绝上传");
            return;
        }
        upload_id = JsonStringField(data, "upload_id");
        const cJSON* cs = cJSON_GetObjectItemCaseSensitive(data, "chunk_size");
        if (cJSON_IsNumber(cs) && cs->valueint >= 65536) {
            chunk_size = std::min<size_t>(static_cast<size_t>(cs->valueint), 4 * 1024 * 1024);
        }
    }
    if (upload_id.empty()) {
        fclose(file);
        finish(false, "服务器返回异常");
        return;
    }

    // 2) 分片上传（每片用 chunked 从文件流式发送，避免大块内部 RAM）
    uint64_t offset = 0;
    static char buf[kHttpBufBytes];
    while (offset < size) {
        const size_t this_chunk = static_cast<size_t>(std::min<uint64_t>(size - offset, chunk_size));
        const std::string url = ApiFilesUploadChunkUrl(upload_id, offset);
        if (url.empty()) {
            fclose(file);
            finish(false, LangString_TASK_API_ERROR);
            return;
        }
        auto http = network->CreateHttp(0);
        if (http == nullptr) {
            fclose(file);
            finish(false, LangString_TASK_CONN_FAIL);
            return;
        }
        http->SetTimeout(60000);
        ApiApplyCommonHeaders(http.get());
        http->SetHeader("Content-Type", "application/octet-stream");
        if (!http->Open("PUT", url)) {
            http->Close();
            fclose(file);
            finish(false, "上传失败，请重试");
            return;
        }
        size_t sent = 0;
        bool write_ok = true;
        while (sent < this_chunk) {
            const size_t want = std::min<size_t>(sizeof(buf), this_chunk - sent);
            const size_t got = fread(buf, 1, want, file);
            if (got == 0) {
                write_ok = false;
                break;
            }
            if (http->Write(buf, got) != static_cast<int>(got)) {
                write_ok = false;
                break;
            }
            sent += got;
        }
        if (write_ok && http->Write("", 0) != 0) {
            write_ok = false;
        }
        if (!write_ok) {
            http->Close();
            fclose(file);
            finish(false, "上传失败，请重试");
            return;
        }
        const int status = http->GetStatusCode();
        response = http->ReadAll();
        http->Close();
        if (status < 200 || status >= 300) {
            ESP_LOGW(kTag, "operation=upload stage=chunk result=failed status=%d offset=%llu", status,
                     static_cast<unsigned long long>(offset));
            fclose(file);
            finish(false, "上传失败，请重试");
            return;
        }
        offset += sent;
        const int pct = static_cast<int>(offset * 100 / size);
        UpdateItem(name, [pct](RecordingItem& it) {
            it.cloud = RecordingCloud::Uploading;
            it.progress = std::min(99, pct);
        }, false);
    }
    fclose(file);
    file = nullptr;

    // 3) 完成上传，获取转写任务 id
    body = "{\"mime\":\"audio/wav\"}";
    if (!HttpRequest("POST", ApiFilesUploadCompleteUrl(upload_id), &body, response, 20000)) {
        finish(false, "上传完成确认失败，请重试");
        return;
    }
    std::string task_id;
    {
        const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> doc(cJSON_Parse(response.c_str()), cJSON_Delete);
        const cJSON* root = doc.get();
        const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
        const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
        if (!cJSON_IsNumber(code) || code->valueint != 0 || !cJSON_IsObject(data)) {
            finish(false, "服务器返回异常");
            return;
        }
        task_id = JsonStringField(data, "task_id");
    }
    UpdateItem(name, [&](RecordingItem& it) {
        it.cloud = RecordingCloud::Transcribing;
        it.progress = 100;
        it.task_id = task_id;
        it.error.clear();
    }, true);
    ESP_LOGI(kTag, "operation=upload result=ok name=%s task=%s", name.c_str(), task_id.c_str());
}

void UploadWorker(void* argp) {
    std::unique_ptr<UploadArg> arg(static_cast<UploadArg*>(argp));
    UploadMain(arg->name);
    s_upload_busy.store(false);
    vTaskDeleteWithCaps(nullptr);
}

} // namespace

bool RecorderStartUpload(const std::string& name) {
    if (name.empty() || s_upload_busy.exchange(true)) {
        return false;
    }
    bool valid = false;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        for (auto& item : s_items) {
            if (item.name == name && (item.cloud == RecordingCloud::Local || item.cloud == RecordingCloud::Failed)) {
                item.cloud = RecordingCloud::Uploading;
                item.progress = 0;
                item.error.clear();
                valid = true;
                PersistIndexLocked();
                s_revision.fetch_add(1, std::memory_order_release);
                break;
            }
        }
    }
    if (!valid) {
        s_upload_busy.store(false);
        return false;
    }
    auto* arg = new (std::nothrow) UploadArg{name};
    if (arg == nullptr ||
        FirmwareCreateTask(UploadWorker, "rec_upload", 16384, arg, configMAX_PRIORITIES - 3, nullptr, tskNO_AFFINITY,
                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        delete arg;
        UpdateItem(name, [](RecordingItem& it) {
            it.cloud = RecordingCloud::Failed;
            it.error = "启动上传失败";
        }, true);
        s_upload_busy.store(false);
        return false;
    }
    return true;
}

namespace {

void PollWorker(void* argp) {
    std::unique_ptr<PollArg> arg(static_cast<PollArg*>(argp));
    PowerNeedHold hold(PowerNeed::OtaDownload);
    if (!Board::GetInstance().EnsureNetworkReady()) {
        s_poll_busy.store(false);
        vTaskDeleteWithCaps(nullptr);
        return;
    }
    for (const auto& entry : arg->entries) {
        std::string response;
        if (!HttpRequest("GET", ApiTaskUrl(entry.task_id), nullptr, response, 15000)) {
            continue;
        }
        const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> doc(cJSON_Parse(response.c_str()), cJSON_Delete);
        const cJSON* root = doc.get();
        const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
        const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
        if (!cJSON_IsNumber(code) || code->valueint != 0 || !cJSON_IsObject(data)) {
            continue;
        }
        const std::string status = JsonStringField(data, "status");
        if (status == "failed") {
            std::string msg = JsonStringField(data, "message");
            if (msg.empty()) {
                msg = "转写失败，请重试";
            }
            UpdateItem(entry.name, [&](RecordingItem& it) {
                it.cloud = RecordingCloud::Failed;
                it.progress = 0;
                it.error = msg;
            }, true);
            continue;
        }
        if (status != "done") {
            continue;
        }
        RecordingItem updated;
        bool found = false;
        {
            std::lock_guard<std::mutex> lock(s_mu);
            for (const auto& item : s_items) {
                if (item.name == entry.name) {
                    updated = item;
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            continue;
        }
        const cJSON* result = cJSON_GetObjectItemCaseSensitive(data, "result");
        std::string doc_id;
        if (cJSON_IsObject(result)) {
            doc_id = JsonStringField(result, "minutes_document_id");
            const std::string title = JsonStringField(result, "minutes_title");
            if (!title.empty()) {
                updated.minutes_title = title;
            }
        }
        if (!doc_id.empty()) {
            std::string doc_resp;
            if (HttpRequest("GET", ApiDocumentUrl(doc_id), nullptr, doc_resp, 15000)) {
                const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> ddoc(cJSON_Parse(doc_resp.c_str()), cJSON_Delete);
                const cJSON* droot = ddoc.get();
                const cJSON* dcode = cJSON_GetObjectItemCaseSensitive(droot, "code");
                const cJSON* ddata = cJSON_GetObjectItemCaseSensitive(droot, "data");
                if (cJSON_IsNumber(dcode) && dcode->valueint == 0 && cJSON_IsObject(ddata)) {
                    ExtractDocument(ddata, updated);
                }
            }
        }
        if (updated.minutes_text.empty()) {
            updated.minutes_text = updated.minutes_title.empty() ? "会议纪要" : updated.minutes_title;
        }
        updated.cloud = RecordingCloud::Done;
        updated.progress = 100;
        updated.error.clear();
        UpdateItem(entry.name, [&](RecordingItem& it) { it = updated; }, true);
        ESP_LOGI(kTag, "operation=poll result=done name=%s title=%s", entry.name.c_str(),
                 updated.minutes_title.c_str());
    }
    s_poll_busy.store(false);
    vTaskDeleteWithCaps(nullptr);
}

} // namespace

void RecorderPollCloud() {
    if (s_poll_busy.exchange(true)) {
        return;
    }
    if (!Board::GetInstance().IsNetworkReady()) {
        s_poll_busy.store(false);
        return;
    }
    std::vector<PollEntry> entries;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        for (const auto& item : s_items) {
            if (item.cloud == RecordingCloud::Transcribing && !item.task_id.empty()) {
                entries.push_back({item.name, item.task_id});
            }
        }
    }
    if (entries.empty()) {
        s_poll_busy.store(false);
        return;
    }
    auto* arg = new (std::nothrow) PollArg{std::move(entries)};
    if (arg == nullptr ||
        FirmwareCreateTask(PollWorker, "rec_poll", 12288, arg, configMAX_PRIORITIES - 3, nullptr, tskNO_AFFINITY,
                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        delete arg;
        s_poll_busy.store(false);
    }
}

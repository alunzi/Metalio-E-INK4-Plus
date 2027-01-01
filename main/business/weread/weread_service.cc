#include "business/weread/weread_service.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include <dirent.h>
#include <esp_err.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cJSON.h>
#include "assets/lang_config.h"
#include "boards/common/board/board.h"
#include "business/reader/book_cover_sidecar.h"
#include "business/reader/book_library.h"
#include "business/cloud/book_cloud_library.h"
#include "infra/network/endpoints/cloudzao_endpoints.h"
#include "infra/network/http/api_http.h"
#include "infra/network/http/download_gate.h"
#include "infra/network/http/http_download_file.h"
#include "infra/storage/sd_file_commit.h"
#include "infra/storage/sd_paths.h"
#include "infra/tasks/task_create.h"
#include "sysmgmt/power/policy/power_policy.h"

namespace {

constexpr const char* TAG = "Weread";
constexpr uint32_t kHttpTimeoutMs = 45000;
constexpr int64_t kShelfTtlUs = 600LL * 1000 * 1000;  // 与 NAS WEREAD_SHELF_TTL_S 对齐
constexpr int kLoginPollIntervalMs = 2000;
constexpr int kPreparePollIntervalMs = 1500;

std::mutex s_mutex;
bool s_loaded = false;
bool s_shelf_syncing = false;
std::atomic<bool> s_shelf_task_active{false};
std::vector<WereadBook> s_books;
bool s_logged_in = false;
bool s_synced_once = false;
std::string s_sync_error;
long long s_synced_at = 0;
int64_t s_last_auto_sync_us = 0;

WereadLoginSnapshot s_login;
std::atomic<uint32_t> s_login_generation{0};

WereadTransferSnapshot s_transfer;
std::atomic<bool> s_transfer_active{false};
std::atomic<bool> s_pause_request{false};
std::mutex s_gate_mutex;
DownloadGate* s_active_gate = nullptr;
std::string s_transfer_book_id;

std::atomic<uint32_t> s_cover_revision{0};
std::atomic<uint32_t> s_cover_done_revision{0};
std::atomic<bool> s_cover_task_active{false};
std::mutex s_cover_extra_mutex;
std::vector<std::string> s_cover_extra_ids;

std::mutex s_store_mutex;
WereadStoreSnapshot s_store;
std::vector<WereadStoreChannel> s_store_channels;
std::vector<WereadStoreChannel> s_store_rankings;
std::vector<WereadStoreChannel> s_store_categories;
std::vector<std::string> s_store_hot_words;
WereadShelfAddSnapshot s_shelf_add;
WereadPhoneQrSnapshot s_phone_qr;
uint32_t s_store_revision = 0;
uint32_t s_store_channels_revision = 0;
uint32_t s_store_hot_revision = 0;
uint32_t s_shelf_add_revision = 0;
uint32_t s_phone_qr_revision = 0;
std::atomic<bool> s_store_task_active{false};
std::atomic<bool> s_store_channels_task_active{false};
std::atomic<bool> s_store_hot_task_active{false};
std::atomic<bool> s_shelf_add_task_active{false};
std::atomic<bool> s_phone_qr_task_active{false};

// ------------------------------------------------------------------ helpers

struct BackgroundTaskArg {
    std::function<void()> fn;
};

void BackgroundTaskRunner(void* arg) {
    auto* task = static_cast<BackgroundTaskArg*>(arg);
    if (task != nullptr && task->fn) {
        task->fn();
    }
    delete task;
    vTaskDelete(nullptr);
}

bool SpawnBackground(const char* name, std::function<void()> fn) {
    auto* arg = new (std::nothrow) BackgroundTaskArg{std::move(fn)};
    if (arg == nullptr) {
        ESP_LOGE(TAG, "task allocation failed name=%s", name);
        return false;
    }
    if (FirmwareCreateTask(BackgroundTaskRunner, name, 12288, arg, tskIDLE_PRIORITY + 2, nullptr, tskNO_AFFINITY,
                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "task create failed name=%s", name);
        delete arg;
        return false;
    }
    return true;
}

bool EnsureWereadDirs() {
    if (access(SD_PATH_WEREAD, F_OK) != 0) {
        if (!SdEnsureDirectory(SD_PATH_WEREAD)) {
            return false;
        }
    }
    if (access(SD_PATH_WEREAD_BOOKS, F_OK) != 0 && !SdEnsureDirectory(SD_PATH_WEREAD_BOOKS)) {
        return false;
    }
    if (access(SD_PATH_WEREAD_TEMP, F_OK) != 0 && !SdEnsureDirectory(SD_PATH_WEREAD_TEMP)) {
        return false;
    }
    if (access(SD_PATH_WEREAD_COVERS, F_OK) != 0 && !SdEnsureDirectory(SD_PATH_WEREAD_COVERS)) {
        return false;
    }
    return true;
}

bool IsSafeBookId(const std::string& id) {
    if (id.empty() || id.size() > 64) {
        return false;
    }
    for (const char ch : id) {
        const bool ok = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        ch == '_' || ch == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

// 公众号在微读书架里是 MP_WXS_<biz> 的「书」；固件里由「公众号」Tab 单独展示，
// 不进入微读书库列表（否则会被当成普通云端书去下载 EPUB）。
bool IsWereadMpBookId(const std::string& id) {
    return id.size() > 7 && id.compare(0, 7, "MP_WXS_") == 0;
}

std::string JsonString(const cJSON* obj, const char* key) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(item) && item->valuestring != nullptr) {
        return item->valuestring;
    }
    if (cJSON_IsNumber(item)) {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(item->valuedouble));
        return buffer;
    }
    return {};
}

long long JsonInt64(const cJSON* obj, const char* key) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsNumber(item)) {
        return static_cast<long long>(item->valuedouble);
    }
    if (cJSON_IsString(item) && item->valuestring != nullptr) {
        return std::atoll(item->valuestring);
    }
    return 0;
}

bool JsonBool(const cJSON* obj, const char* key) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsTrue(item) || (cJSON_IsNumber(item) && item->valueint != 0);
}

// ------------------------------------------------------------------- HTTP

struct HttpResult {
    bool requested = false;
    int status = 0;
    std::string body;
    std::string error;
};

HttpResult ApiRequest(const char* method, const std::string& path, const std::string& body = "") {
    HttpResult out;
    PowerNeedHold hold_net(PowerNeed::OtaDownload);
    auto& board = Board::GetInstance();
    if (!board.EnsureNetworkReady()) {
        out.error = LangString_TASK_NET_NOT_READY;
        return out;
    }
    auto network = board.GetNetwork();
    if (network == nullptr) {
        out.error = LangString_TASK_NO_NETWORK;
        return out;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        out.error = LangString_TASK_CONN_FAIL;
        return out;
    }
    http->SetTimeout(kHttpTimeoutMs);
    ApiApplyJsonHeaders(http.get());
    const std::string url = std::string(cloudzao_host) + path;
    if (std::strcmp(method, "POST") == 0 || std::strcmp(method, "PUT") == 0 || std::strcmp(method, "DELETE") == 0) {
        std::string payload = body.empty() ? std::string("{}") : body;
        http->SetContent(std::move(payload));
    }
    if (!http->Open(method, url.c_str())) {
        out.error = LangString_TASK_REQUEST_FAIL;
        ESP_LOGW(TAG, "http open failed method=%s path=%s err=%d", method, path.c_str(), http->GetLastError());
        return out;
    }
    out.requested = true;
    out.status = http->GetStatusCode();
    out.body = http->ReadAll();
    http->Close();
    return out;
}

// ------------------------------------------------------------- cover cache

std::string SafeCoverPath(const std::string& book_id) {
    if (!IsSafeBookId(book_id)) {
        return {};
    }
    return std::string(SD_PATH_WEREAD_COVERS) + "/" + book_id + ".jpg";
}

void CoverWorker() {
    struct Guard {
        ~Guard() {
            s_cover_task_active.store(false, std::memory_order_release);
            bool more = false;
            {
                std::lock_guard<std::mutex> lock(s_cover_extra_mutex);
                more = !s_cover_extra_ids.empty();
            }
            bool expected = false;
            if (more && s_cover_task_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
                if (!SpawnBackground("weread_covers", CoverWorker)) {
                    s_cover_task_active.store(false, std::memory_order_release);
                }
            }
        }
    } guard;
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        for (const auto& book : s_books) {
            if (!book.cover_url.empty()) {
                ids.push_back(book.book_id);
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(s_cover_extra_mutex);
        ids.insert(ids.end(), s_cover_extra_ids.begin(), s_cover_extra_ids.end());
        s_cover_extra_ids.clear();
    }
    // 保持书架在前、书城列表在后的顺序去重，让当前页封面优先下载
    std::vector<std::string> ordered;
    ordered.reserve(ids.size());
    for (const auto& id : ids) {
        if (std::find(ordered.begin(), ordered.end(), id) == ordered.end()) {
            ordered.push_back(id);
        }
    }
    ids.swap(ordered);
    if (ids.empty() || !EnsureWereadDirs()) {
        return;
    }
    bool changed = false;
    for (const auto& book_id : ids) {
        const std::string path = SafeCoverPath(book_id);
        if (path.empty() || access(path.c_str(), R_OK) == 0) {
            continue;
        }
        char url[160];
        std::snprintf(url, sizeof(url), "/api/weread/books/%s/cover", book_id.c_str());
        HttpResult res = ApiRequest("GET", url);
        if (!res.requested || res.status != 200 || res.body.size() < 64 || res.body.size() > 2 * 1024 * 1024) {
            continue;
        }
        const auto* data = reinterpret_cast<const unsigned char*>(res.body.data());
        const bool jpeg = res.body.size() >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF;
        const bool png = res.body.size() >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G';
        if (!jpeg && !png) {
            continue;
        }
        const std::string tmp = path + ".tmp";
        FILE* file = std::fopen(tmp.c_str(), "wb");
        if (file == nullptr) {
            continue;
        }
        const bool written = std::fwrite(res.body.data(), 1, res.body.size(), file) == res.body.size();
        std::fclose(file);
        if (written && rename(tmp.c_str(), path.c_str()) == 0) {
            changed = true;
            // 每落盘一张就递增，UI 可逐张增量填充封面，不必等整批结束
            s_cover_done_revision.fetch_add(1, std::memory_order_acq_rel);
        } else {
            unlink(tmp.c_str());
        }
    }
    if (changed) {
        s_cover_revision.fetch_add(1, std::memory_order_acq_rel);
        ESP_LOGI(TAG, "cover cache updated");
    }
}

void QueueCoversAsync(const std::vector<std::string>& ids) {
    if (!ids.empty()) {
        std::lock_guard<std::mutex> lock(s_cover_extra_mutex);
        s_cover_extra_ids.insert(s_cover_extra_ids.end(), ids.begin(), ids.end());
    }
    bool expected = false;
    if (!s_cover_task_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    if (!SpawnBackground("weread_covers", CoverWorker)) {
        s_cover_task_active.store(false, std::memory_order_release);
    }
}

void EnsureCoversAsync() {
    QueueCoversAsync({});
}

// ---------------------------------------------------------------- 书城数据

std::string StoreUrlEncode(const std::string& value) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3);
    for (unsigned char ch : value) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' ||
            ch == '_' || ch == '.' || ch == '~') {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back('%');
            out.push_back(kHex[ch >> 4]);
            out.push_back(kHex[ch & 0x0F]);
        }
    }
    return out;
}

WereadStoreBook ParseStoreBook(const cJSON* obj) {
    WereadStoreBook book;
    if (!cJSON_IsObject(obj)) {
        return book;
    }
    book.book_id = JsonString(obj, "book_id");
    book.title = JsonString(obj, "title");
    book.author = JsonString(obj, "author");
    book.category = JsonString(obj, "category");
    book.intro = JsonString(obj, "intro");
    book.rating = static_cast<int>(std::clamp<long long>(JsonInt64(obj, "rating"), 0, 1000));
    book.rating_count = static_cast<int>(std::clamp<long long>(JsonInt64(obj, "rating_count"), 0, 2000000000LL));
    book.reading_count = static_cast<int>(std::clamp<long long>(JsonInt64(obj, "reading_count"), 0, 2000000000LL));
    book.in_shelf = JsonBool(obj, "in_shelf");
    book.free = JsonBool(obj, "free");
    book.soldout = JsonBool(obj, "soldout");
    const cJSON* price = cJSON_GetObjectItemCaseSensitive(obj, "price");
    if (cJSON_IsNumber(price)) {
        book.price = price->valuedouble;
    }
    return book;
}

bool ParseStoreBooks(const cJSON* arr, std::vector<WereadStoreBook>* out) {
    if (!cJSON_IsArray(arr) || out == nullptr) {
        return false;
    }
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, arr) {
        WereadStoreBook book = ParseStoreBook(item);
        if (book.book_id.empty() || book.title.empty()) {
            continue;
        }
        out->push_back(std::move(book));
    }
    return true;
}

void StoreListWorker(std::string channel, bool append, int max_index) {
    struct Guard {
        ~Guard() { s_store_task_active.store(false, std::memory_order_release); }
    } guard;
    char path[320];
    std::snprintf(path, sizeof(path), "/api/weread/store/list?channel=%s&max_index=%d", StoreUrlEncode(channel).c_str(),
                  max_index);
    HttpResult res = ApiRequest("GET", path);
    std::string error;
    std::vector<WereadStoreBook> books;
    int next_index = max_index;
    bool has_more = false;
    if (!res.requested) {
        error = res.error.empty() ? LangString_TASK_NET_NOT_READY : res.error;
    } else if (res.status != 200) {
        error = "书城加载失败（HTTP " + std::to_string(res.status) + "）";
    } else {
        cJSON* root = cJSON_Parse(res.body.c_str());
        const cJSON* data = root != nullptr ? cJSON_GetObjectItemCaseSensitive(root, "data") : nullptr;
        if (root == nullptr || !cJSON_IsObject(data)) {
            error = "书城返回数据异常";
        } else {
            ParseStoreBooks(cJSON_GetObjectItemCaseSensitive(data, "books"), &books);
            next_index = static_cast<int>(std::max<long long>(0, JsonInt64(data, "next_max_index")));
            has_more = JsonBool(data, "has_more");
        }
        if (root != nullptr) {
            cJSON_Delete(root);
        }
    }
    {
        std::lock_guard<std::mutex> lock(s_store_mutex);
        if (!append || s_store.mode != "list" || s_store.channel != channel) {
            s_store = {};
            s_store.mode = "list";
            s_store.channel = channel;
        }
        if (!error.empty() && append) {
            // 追加失败保留已有列表，仅提示错误
            s_store.error = error;
        } else {
            s_store.error = error;
            if (error.empty()) {
                for (auto& book : books) {
                    bool dup = false;
                    for (const auto& existing : s_store.books) {
                        if (existing.book_id == book.book_id) {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup) {
                        s_store.books.push_back(std::move(book));
                    }
                }
            }
        }
        s_store.loaded = error.empty() || append;
        s_store.loading = false;
        s_store.next_max_index = next_index;
        s_store.has_more = error.empty() ? has_more : s_store.has_more;
        s_store.keyword.clear();
        s_store_revision++;
    }
    if (error.empty()) {
        WereadStoreFetchCoversAsync();
    }
}

void StoreSearchWorker(std::string keyword) {
    struct Guard {
        ~Guard() { s_store_task_active.store(false, std::memory_order_release); }
    } guard;
    char path[320];
    std::snprintf(path, sizeof(path), "/api/weread/search?q=%s", StoreUrlEncode(keyword).c_str());
    HttpResult res = ApiRequest("GET", path);
    std::string error;
    std::vector<WereadStoreBook> books;
    if (!res.requested) {
        error = res.error.empty() ? LangString_TASK_NET_NOT_READY : res.error;
    } else if (res.status != 200) {
        error = "搜索失败（HTTP " + std::to_string(res.status) + "）";
    } else {
        cJSON* root = cJSON_Parse(res.body.c_str());
        const cJSON* data = root != nullptr ? cJSON_GetObjectItemCaseSensitive(root, "data") : nullptr;
        if (root == nullptr || !cJSON_IsObject(data)) {
            error = "搜索返回数据异常";
        } else {
            ParseStoreBooks(cJSON_GetObjectItemCaseSensitive(data, "books"), &books);
        }
        if (root != nullptr) {
            cJSON_Delete(root);
        }
    }
    {
        std::lock_guard<std::mutex> lock(s_store_mutex);
        s_store = {};
        s_store.mode = "search";
        s_store.keyword = keyword;
        s_store.error = error;
        s_store.loaded = error.empty();
        s_store.loading = false;
        if (error.empty()) {
            s_store.books = std::move(books);
        }
        s_store_revision++;
    }
    if (error.empty()) {
        WereadStoreFetchCoversAsync();
    }
}

void ParseStoreChannels(const cJSON* arr, std::vector<WereadStoreChannel>* out) {
    if (!cJSON_IsArray(arr) || out == nullptr) {
        return;
    }
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, arr) {
        WereadStoreChannel ch;
        ch.id = JsonString(item, "id");
        ch.title = JsonString(item, "title");
        ch.short_title = JsonString(item, "short");
        if (!ch.id.empty() && !ch.title.empty()) {
            if (ch.short_title.empty()) {
                ch.short_title = ch.title;
            }
            out->push_back(std::move(ch));
        }
    }
}

void StoreChannelsWorker() {
    struct Guard {
        ~Guard() { s_store_channels_task_active.store(false, std::memory_order_release); }
    } guard;
    HttpResult res = ApiRequest("GET", "/api/weread/store/channels");
    if (!res.requested || res.status != 200) {
        return;
    }
    cJSON* root = cJSON_Parse(res.body.c_str());
    const cJSON* data = root != nullptr ? cJSON_GetObjectItemCaseSensitive(root, "data") : nullptr;
    std::vector<WereadStoreChannel> top;
    std::vector<WereadStoreChannel> rankings;
    std::vector<WereadStoreChannel> categories;
    if (data != nullptr) {
        ParseStoreChannels(cJSON_GetObjectItemCaseSensitive(data, "channels"), &top);
        ParseStoreChannels(cJSON_GetObjectItemCaseSensitive(data, "rankings"), &rankings);
        ParseStoreChannels(cJSON_GetObjectItemCaseSensitive(data, "categories"), &categories);
    }
    if (root != nullptr) {
        cJSON_Delete(root);
    }
    if (!top.empty()) {
        std::lock_guard<std::mutex> lock(s_store_mutex);
        s_store_channels = std::move(top);
        if (!rankings.empty()) {
            s_store_rankings = std::move(rankings);
        }
        if (!categories.empty()) {
            s_store_categories = std::move(categories);
        }
        s_store_channels_revision++;
    }
}

void StoreHotWordsWorker() {
    struct Guard {
        ~Guard() { s_store_hot_task_active.store(false, std::memory_order_release); }
    } guard;
    HttpResult res = ApiRequest("GET", "/api/weread/search/hot");
    if (!res.requested || res.status != 200) {
        return;
    }
    cJSON* root = cJSON_Parse(res.body.c_str());
    const cJSON* data = root != nullptr ? cJSON_GetObjectItemCaseSensitive(root, "data") : nullptr;
    const cJSON* words = data != nullptr ? cJSON_GetObjectItemCaseSensitive(data, "words") : nullptr;
    std::vector<std::string> parsed;
    if (cJSON_IsArray(words)) {
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, words) {
            if (cJSON_IsString(item) && item->valuestring != nullptr && item->valuestring[0] != '\0') {
                parsed.emplace_back(item->valuestring);
            }
        }
    }
    if (root != nullptr) {
        cJSON_Delete(root);
    }
    if (!parsed.empty()) {
        std::lock_guard<std::mutex> lock(s_store_mutex);
        s_store_hot_words = std::move(parsed);
        s_store_hot_revision++;
    }
}

void PhoneQrWorker() {
    struct Guard {
        ~Guard() { s_phone_qr_task_active.store(false, std::memory_order_release); }
    } guard;
    HttpResult res = ApiRequest("POST", "/api/weread/search/qr", "{}");
    bool ok = false;
    std::string url;
    std::string error;
    if (!res.requested) {
        error = res.error.empty() ? LangString_TASK_NET_NOT_READY : res.error;
    } else if (res.status != 200) {
        error = "生成二维码失败（HTTP " + std::to_string(res.status) + "）";
    } else {
        cJSON* root = cJSON_Parse(res.body.c_str());
        const cJSON* data = root != nullptr ? cJSON_GetObjectItemCaseSensitive(root, "data") : nullptr;
        const cJSON* url_item = data != nullptr ? cJSON_GetObjectItemCaseSensitive(data, "url") : nullptr;
        if (cJSON_IsString(url_item) && url_item->valuestring != nullptr && url_item->valuestring[0] != '\0') {
            ok = true;
            url = url_item->valuestring;
        } else {
            error = "生成二维码失败";
        }
        if (root != nullptr) {
            cJSON_Delete(root);
        }
    }
    std::lock_guard<std::mutex> lock(s_store_mutex);
    s_phone_qr.loading = false;
    s_phone_qr.ok = ok;
    s_phone_qr.url = url;
    s_phone_qr.error = error;
    s_phone_qr_revision++;
}

void ShelfAddWorker(std::string book_id) {
    struct Guard {
        ~Guard() { s_shelf_add_task_active.store(false, std::memory_order_release); }
    } guard;
    cJSON* body = cJSON_CreateObject();
    std::string payload = "{}";
    if (body != nullptr) {
        cJSON_AddStringToObject(body, "book_id", book_id.c_str());
        char* text = cJSON_PrintUnformatted(body);
        if (text != nullptr) {
            payload = text;
            cJSON_free(text);
        }
        cJSON_Delete(body);
    }
    HttpResult res = ApiRequest("POST", "/api/weread/shelf/books", payload);
    bool ok = false;
    std::string error;
    if (!res.requested) {
        error = res.error.empty() ? LangString_TASK_NET_NOT_READY : res.error;
    } else if (res.status != 200) {
        cJSON* root = cJSON_Parse(res.body.c_str());
        const cJSON* msg = root != nullptr ? cJSON_GetObjectItemCaseSensitive(root, "msg") : nullptr;
        if (cJSON_IsString(msg) && msg->valuestring != nullptr && msg->valuestring[0] != '\0') {
            error = msg->valuestring;
        } else {
            error = "加入书架失败（HTTP " + std::to_string(res.status) + "）";
        }
        if (root != nullptr) {
            cJSON_Delete(root);
        }
    } else {
        cJSON* root = cJSON_Parse(res.body.c_str());
        const cJSON* code = root != nullptr ? cJSON_GetObjectItemCaseSensitive(root, "code") : nullptr;
        const cJSON* msg = root != nullptr ? cJSON_GetObjectItemCaseSensitive(root, "msg") : nullptr;
        ok = cJSON_IsNumber(code) && code->valueint == 0;
        if (!ok) {
            error = (cJSON_IsString(msg) && msg->valuestring != nullptr && msg->valuestring[0] != '\0')
                        ? msg->valuestring
                        : "加入书架失败";
        }
        if (root != nullptr) {
            cJSON_Delete(root);
        }
    }
    {
        std::lock_guard<std::mutex> lock(s_store_mutex);
        if (ok) {
            for (auto& book : s_store.books) {
                if (book.book_id == book_id) {
                    book.in_shelf = true;
                }
            }
            s_store_revision++;
        }
        s_shelf_add.book_id = book_id;
        s_shelf_add.busy = false;
        s_shelf_add.ok = ok;
        s_shelf_add.failed = !ok;
        s_shelf_add.error = error;
        s_shelf_add_revision++;
    }
    if (ok) {
        WereadRefreshShelfAsync(true);
    }
}

// ------------------------------------------------------------- shelf cache

void SaveShelfCacheLocked() {
    // 持锁调用；仅写小 JSON 文件，耗时可控。
    if (!EnsureWereadDirs()) {
        return;
    }
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return;
    }
    cJSON_AddNumberToObject(root, "synced_at", static_cast<double>(s_synced_at));
    cJSON* books = cJSON_AddArrayToObject(root, "books");
    for (const auto& book : s_books) {
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr) {
            continue;
        }
        cJSON_AddStringToObject(item, "book_id", book.book_id.c_str());
        cJSON_AddStringToObject(item, "title", book.title.c_str());
        cJSON_AddStringToObject(item, "author", book.author.c_str());
        cJSON_AddStringToObject(item, "cover_url", book.cover_url.c_str());
        cJSON_AddNumberToObject(item, "read_update_time", static_cast<double>(book.read_update_time));
        cJSON_AddItemToArray(books, item);
    }
    char* text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (text == nullptr) {
        return;
    }
    const std::string tmp = std::string(SD_PATH_WEREAD_SHELF) + ".tmp";
    FILE* file = std::fopen(tmp.c_str(), "wb");
    if (file != nullptr) {
        const size_t length = std::strlen(text);
        const bool written = std::fwrite(text, 1, length, file) == length;
        std::fclose(file);
        if (written) {
            rename(tmp.c_str(), SD_PATH_WEREAD_SHELF);
        } else {
            unlink(tmp.c_str());
        }
    }
    std::free(text);
}

void LoadShelfCacheLocked() {
    FILE* file = std::fopen(SD_PATH_WEREAD_SHELF, "rb");
    if (file == nullptr) {
        return;
    }
    std::fseek(file, 0, SEEK_END);
    const long length = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    if (length <= 0 || length > 1024 * 1024) {
        std::fclose(file);
        return;
    }
    std::string text(static_cast<size_t>(length), '\0');
    const size_t read = std::fread(text.data(), 1, static_cast<size_t>(length), file);
    std::fclose(file);
    if (read != static_cast<size_t>(length)) {
        return;
    }
    cJSON* root = cJSON_Parse(text.c_str());
    if (root == nullptr) {
        return;
    }
    s_synced_at = JsonInt64(root, "synced_at");
    s_books.clear();
    const cJSON* books = cJSON_GetObjectItemCaseSensitive(root, "books");
    if (cJSON_IsArray(books)) {
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, books) {
            if (!cJSON_IsObject(item)) {
                continue;
            }
            WereadBook book;
            book.book_id = JsonString(item, "book_id");
            if (!IsSafeBookId(book.book_id) || IsWereadMpBookId(book.book_id)) {
                continue;
            }
            book.title = JsonString(item, "title");
            book.author = JsonString(item, "author");
            book.cover_url = JsonString(item, "cover_url");
            book.read_update_time = JsonInt64(item, "read_update_time");
            s_books.push_back(std::move(book));
        }
    }
    s_logged_in = !s_books.empty();
    s_loaded = true;
    cJSON_Delete(root);
}

void UpdateLocalFlagsLocked() {
    for (auto& book : s_books) {
        const std::string path = WereadLocalPath(book.book_id);
        struct stat st{};
        if (stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            book.local = true;
            book.file_size = static_cast<uint64_t>(st.st_size);
        } else {
            book.local = false;
            book.file_size = 0;
        }
    }
}

// ------------------------------------------------------------ shelf sync

void RefreshShelfWorker(bool refresh_remote) {
    struct Guard {
        ~Guard() { s_shelf_task_active.store(false, std::memory_order_release); }
    } guard;
    const std::string path = refresh_remote ? "/api/weread/shelf?refresh=1" : "/api/weread/shelf";
    HttpResult res = ApiRequest("GET", path);
    if (!res.requested) {
        ESP_LOGW(TAG, "shelf sync network error: %s", res.error.c_str());
        std::lock_guard<std::mutex> lock(s_mutex);
        s_loaded = true;
        s_synced_once = true;
        s_sync_error = res.error.empty() ? "连接 NAS 失败" : res.error;
        s_shelf_syncing = false;
        return;
    }
    if (res.status == 401) {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_logged_in = false;
        s_loaded = true;
        s_synced_once = true;
        s_sync_error.clear();
        s_shelf_syncing = false;
        return;
    }
    cJSON* root = cJSON_Parse(res.body.c_str());
    if (root == nullptr) {
        ESP_LOGW(TAG, "shelf sync invalid json status=%d", res.status);
        std::lock_guard<std::mutex> lock(s_mutex);
        s_loaded = true;
        s_synced_once = true;
        s_sync_error = "书架数据解析失败";
        s_shelf_syncing = false;
        return;
    }
    const int code = static_cast<int>(JsonInt64(root, "code"));
    const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (res.status != 200 || code != 0 || !cJSON_IsObject(data)) {
        ESP_LOGW(TAG, "shelf sync failed status=%d code=%d", res.status, code);
        cJSON_Delete(root);
        std::lock_guard<std::mutex> lock(s_mutex);
        s_loaded = true;
        s_synced_once = true;
        s_sync_error = "同步书架失败";
        s_shelf_syncing = false;
        return;
    }
    std::vector<WereadBook> books;
    const cJSON* arr = cJSON_GetObjectItemCaseSensitive(data, "books");
    if (cJSON_IsArray(arr)) {
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, arr) {
            if (!cJSON_IsObject(item)) {
                continue;
            }
            WereadBook book;
            book.book_id = JsonString(item, "book_id");
            if (!IsSafeBookId(book.book_id) || IsWereadMpBookId(book.book_id)) {
                continue;
            }
            book.title = JsonString(item, "title");
            if (book.title.empty()) {
                book.title = "未命名";
            }
            book.author = JsonString(item, "author");
            book.cover_url = JsonString(item, "cover");
            book.read_update_time = JsonInt64(item, "read_update_time");
            books.push_back(std::move(book));
        }
    }
    const long long synced_at = JsonInt64(data, "synced_at");
    cJSON_Delete(root);
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_books = std::move(books);
        s_synced_at = synced_at > 0 ? synced_at : static_cast<long long>(esp_timer_get_time() / 1000000LL);
        s_logged_in = true;
        s_loaded = true;
        s_synced_once = true;
        s_sync_error.clear();
        s_shelf_syncing = false;
        s_last_auto_sync_us = esp_timer_get_time();
        SaveShelfCacheLocked();
        UpdateLocalFlagsLocked();
    }
    ESP_LOGI(TAG, "shelf synced books=%u", static_cast<unsigned>(WereadBooksSnapshot().size()));
    EnsureCoversAsync();
}

// ------------------------------------------------------------- login flow

void LoginWorker(uint32_t generation) {
    auto still_current = [&]() { return s_login_generation.load(std::memory_order_acquire) == generation; };
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_login = {};
        s_login.state = WereadLoginState::kStarting;
        s_login.message = "正在获取登录二维码…";
    }
    HttpResult res = ApiRequest("POST", "/api/weread/login/qr", "{}");
    if (!still_current()) {
        return;
    }
    if (!res.requested || res.status != 200) {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_login.state = WereadLoginState::kError;
        s_login.message = res.error.empty() ? "获取登录二维码失败" : res.error;
        return;
    }
    cJSON* root = cJSON_Parse(res.body.c_str());
    std::string uid, qr_url;
    int expires_in = 240;
    if (root != nullptr) {
        const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
        if (cJSON_IsObject(data)) {
            uid = JsonString(data, "uid");
            qr_url = JsonString(data, "qr_url");
            const long long exp = JsonInt64(data, "expires_in");
            if (exp > 0) {
                expires_in = static_cast<int>(exp);
            }
        }
        cJSON_Delete(root);
    }
    if (uid.empty()) {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_login.state = WereadLoginState::kError;
        s_login.message = "二维码数据无效";
        return;
    }
    const int64_t deadline_us = esp_timer_get_time() + static_cast<int64_t>(expires_in) * 1000000LL;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_login.state = WereadLoginState::kWaiting;
        s_login.uid = uid;
        s_login.qr_url = qr_url;
        s_login.message = "打开微信「扫一扫」";
        s_login.remaining_s = expires_in;
    }
    const std::string poll_path = "/api/weread/login/qr/" + uid;
    while (still_current()) {
        vTaskDelay(pdMS_TO_TICKS(kLoginPollIntervalMs));
        if (!still_current()) {
            return;
        }
        const int64_t now = esp_timer_get_time();
        const int remaining = static_cast<int>((deadline_us - now) / 1000000LL);
        if (remaining <= 0) {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (s_login_generation.load(std::memory_order_acquire) == generation) {
                s_login.state = WereadLoginState::kExpired;
                s_login.remaining_s = 0;
                s_login.message = "二维码已过期，请刷新";
            }
            return;
        }
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_login.remaining_s = remaining;
        }
        HttpResult poll = ApiRequest("GET", poll_path);
        if (!still_current()) {
            return;
        }
        if (!poll.requested || poll.status != 200) {
            continue;  // 网络抖动，继续等到过期
        }
        cJSON* doc = cJSON_Parse(poll.body.c_str());
        if (doc == nullptr) {
            continue;
        }
        const cJSON* data = cJSON_GetObjectItemCaseSensitive(doc, "data");
        const std::string state = cJSON_IsObject(data) ? JsonString(data, "state") : std::string();
        const std::string message = cJSON_IsObject(data) ? JsonString(data, "message") : std::string();
        cJSON_Delete(doc);
        if (state == "confirmed") {
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                s_login.state = WereadLoginState::kConfirmed;
                s_login.message = "登录成功";
                s_logged_in = true;
                s_last_auto_sync_us = 0;
            }
            ESP_LOGI(TAG, "login confirmed");
            WereadRefreshShelfAsync(true);
            return;
        }
        if (state == "scanned") {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_login.state = WereadLoginState::kScanned;
            s_login.message = "已扫码，请在手机上确认";
            continue;
        }
        if (state == "expired") {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_login.state = WereadLoginState::kExpired;
            s_login.message = message.empty() ? "二维码已过期，请刷新" : message;
            return;
        }
        if (state == "error") {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_login.state = WereadLoginState::kError;
            s_login.message = message.empty() ? "登录失败" : message;
            return;
        }
        // waiting / 未知状态：保持轮询
        std::lock_guard<std::mutex> lock(s_mutex);
        if (!message.empty()) {
            s_login.message = message;
        }
    }
}

// ---------------------------------------------------------- download flow

void TransferProgressCallback(int percent, void* user) {
    (void)user;
    if (percent < 0) {
        percent = 0;
    }
    if (percent > 100) {
        percent = 100;
    }
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_transfer.state == WereadTransferState::kDownloading) {
        s_transfer.progress = 80 + percent * 20 / 100;
        s_transfer.message = "下载到 SD 卡";
    }
}

void SetTransfer(WereadTransferState state, int progress, const std::string& message) {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_transfer.state = state;
    s_transfer.progress = progress;
    s_transfer.message = message;
}

void DownloadWorker(std::string book_id) {
    struct Guard {
        ~Guard() {
            {
                std::lock_guard<std::mutex> lock(s_gate_mutex);
                s_active_gate = nullptr;
            }
            s_pause_request.store(false, std::memory_order_release);
            s_transfer_active.store(false, std::memory_order_release);
            std::lock_guard<std::mutex> lock(s_mutex);
            s_transfer_book_id.clear();
        }
    } guard;
    s_pause_request.store(false, std::memory_order_release);
    if (!EnsureWereadDirs()) {
        SetTransfer(WereadTransferState::kFailed, 0, "SD 卡不可用");
        return;
    }
    const std::string prepare_path = "/api/weread/books/" + book_id + "/prepare";
    const std::string pause_path = "/api/weread/books/" + book_id + "/pause";
    const std::string status_path = "/api/weread/books/" + book_id + "/status";
    HttpResult res = ApiRequest("POST", prepare_path, "{}");
    if (!res.requested) {
        SetTransfer(WereadTransferState::kFailed, 0, res.error);
        return;
    }
    if (res.status == 401) {
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_logged_in = false;
        }
        SetTransfer(WereadTransferState::kFailed, 0, "未登录或登录已失效");
        return;
    }
    SetTransfer(WereadTransferState::kPreparing, 2, "NAS 正在准备电子书");

    std::string sha256;
    uint64_t expected_size = 0;
    bool ready = false;
    int empty_polls = 0;
    int last_scaled = 2;
    bool pause_sent = false;
    const int64_t deadline_us = esp_timer_get_time() + 15LL * 60 * 1000000LL;  // 最多等 15 分钟
    for (int poll = 0; poll < 600 && esp_timer_get_time() < deadline_us; ++poll) {
        vTaskDelay(pdMS_TO_TICKS(kPreparePollIntervalMs));
        const bool pause_wanted = s_pause_request.load(std::memory_order_acquire);
        if (pause_wanted && !pause_sent) {
            pause_sent = true;
            ApiRequest("POST", pause_path, "{}");
            SetTransfer(WereadTransferState::kPreparing, last_scaled, "正在暂停…");
        }
        HttpResult st = ApiRequest("GET", status_path);
        if (!st.requested) {
            continue;
        }
        if (st.status == 401) {
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                s_logged_in = false;
            }
            SetTransfer(WereadTransferState::kFailed, 0, "未登录或登录已失效");
            return;
        }
        cJSON* doc = cJSON_Parse(st.body.c_str());
        if (doc == nullptr) {
            continue;
        }
        const cJSON* data = cJSON_GetObjectItemCaseSensitive(doc, "data");
        if (!cJSON_IsObject(data)) {
            cJSON_Delete(doc);
            continue;
        }
        const std::string state = JsonString(data, "state");
        const std::string message = JsonString(data, "message");
        double progress = 0.0;
        const cJSON* progress_item = cJSON_GetObjectItemCaseSensitive(data, "progress");
        if (cJSON_IsNumber(progress_item)) {
            progress = progress_item->valuedouble;
        }
        sha256 = JsonString(data, "sha256");
        expected_size = static_cast<uint64_t>(std::max<long long>(0, JsonInt64(data, "size")));
        const bool prepared = JsonBool(data, "prepared");
        cJSON_Delete(doc);
        if (state == "paused") {
            SetTransfer(WereadTransferState::kPaused, last_scaled, "已暂停");
            return;
        }
        if (state == "ready" || prepared) {
            if (s_pause_request.load(std::memory_order_acquire)) {
                SetTransfer(WereadTransferState::kPaused, 80, "已暂停");
                return;
            }
            ready = true;
            break;
        }
        if (state == "failed") {
            if (s_pause_request.load(std::memory_order_acquire)) {
                SetTransfer(WereadTransferState::kPaused, last_scaled, "已暂停");
                return;
            }
            SetTransfer(WereadTransferState::kFailed, 0, message.empty() ? "准备失败" : message);
            return;
        }
        if (state == "queued" || state == "preparing") {
            const int scaled = 5 + static_cast<int>(std::clamp(progress, 0.0, 1.0) * 75.0);
            last_scaled = scaled;
            if (pause_wanted) {
                SetTransfer(WereadTransferState::kPreparing, scaled, "正在暂停…");
            } else {
                SetTransfer(WereadTransferState::kPreparing, scaled,
                            message.empty() ? "NAS 正在准备电子书" : message);
            }
            continue;
        }
        if (state == "idle") {
            if (pause_wanted || pause_sent) {
                SetTransfer(WereadTransferState::kPaused, 0, "已暂停");
                return;
            }
            if (++empty_polls >= 3) {
                // NAS 任务可能被重启取消，重新触发准备。
                empty_polls = 0;
                ApiRequest("POST", prepare_path, "{}");
            }
            continue;
        }
    }
    if (!ready) {
        SetTransfer(WereadTransferState::kFailed, 0, "准备超时，请稍后重试");
        return;
    }

    const std::string final_path = WereadLocalPath(book_id);
    const std::string tmp_path = std::string(SD_PATH_WEREAD_TEMP) + "/" + book_id + ".epub.tmp";
    unlink(tmp_path.c_str());
    SetTransfer(WereadTransferState::kDownloading, 80, "下载到 SD 卡");
    const std::string url = std::string(cloudzao_host) + "/api/weread/books/" + book_id + "/file";
    std::string err;
    bool ok = false;
    {
        DownloadGate gate;
        {
            std::lock_guard<std::mutex> lock(s_gate_mutex);
            s_active_gate = &gate;
        }
        PowerNeedHold hold_net(PowerNeed::OtaDownload);
        if (!Board::GetInstance().EnsureNetworkReady()) {
            err = LangString_TASK_NET_NOT_READY;
        } else {
            ok = DownloadHttpToFile(url.c_str(), tmp_path.c_str(), sha256.empty() ? nullptr : sha256.c_str(),
                                    expected_size, TransferProgressCallback, nullptr, err, &gate, nullptr,
                                    HttpDownloadIdentity::Device);
        }
        {
            std::lock_guard<std::mutex> lock(s_gate_mutex);
            if (s_active_gate == &gate) {
                s_active_gate = nullptr;
            }
        }
    }
    if (!ok) {
        unlink(tmp_path.c_str());
        if (s_pause_request.load(std::memory_order_acquire)) {
            int paused_pct = 80;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                paused_pct = std::clamp(s_transfer.progress, 0, 100);
            }
            SetTransfer(WereadTransferState::kPaused, paused_pct, "已暂停");
            return;
        }
        SetTransfer(WereadTransferState::kFailed, 0, err.empty() ? "下载失败" : err);
        return;
    }
    s_pause_request.store(false, std::memory_order_release);
    const auto commit = SdCommitFile(tmp_path, final_path, true);
    if (commit != SdCommitResult::Ok) {
        unlink(tmp_path.c_str());
        SetTransfer(WereadTransferState::kFailed, 0, "保存到 SD 卡失败");
        return;
    }
    DeleteBookCoverSidecar(final_path.c_str());
    if (!SaveBookCoverSidecar(final_path.c_str())) {
        ESP_LOGW(TAG, "cover sidecar unavailable book=%s", book_id.c_str());
    }
    InvalidateBookLibraryCache();
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        UpdateLocalFlagsLocked();
    }
    SetTransfer(WereadTransferState::kDone, 100, "已下载");
    ESP_LOGI(TAG, "download done book=%s bytes=%llu", book_id.c_str(), static_cast<unsigned long long>(expected_size));
}

}  // namespace

// ----------------------------------------------------------------- public

void WereadEnsureLoaded() {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_loaded) {
        return;
    }
    s_loaded = true;
    LoadShelfCacheLocked();
    UpdateLocalFlagsLocked();
}

std::vector<WereadBook> WereadBooksSnapshot() {
    WereadEnsureLoaded();
    std::lock_guard<std::mutex> lock(s_mutex);
    UpdateLocalFlagsLocked();
    return s_books;
}

WereadStatusSnapshot WereadStatusSnapshotGet() {
    WereadEnsureLoaded();
    WereadStatusSnapshot out;
    std::lock_guard<std::mutex> lock(s_mutex);
    out.loaded = s_loaded;
    out.logged_in = s_logged_in;
    out.syncing = s_shelf_syncing;
    out.synced = s_synced_once;
    out.error = s_sync_error;
    out.shelf_count = static_cast<int>(s_books.size());
    out.synced_at = s_synced_at;
    return out;
}

WereadLoginSnapshot WereadLoginSnapshotGet() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_login;
}

WereadTransferSnapshot WereadTransferSnapshotGet() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_transfer;
}

std::string WereadLocalPath(const std::string& book_id) {
    if (!IsSafeBookId(book_id)) {
        return {};
    }
    return std::string(SD_PATH_WEREAD_BOOKS) + "/" + book_id + ".epub";
}

bool WereadIsLocal(const std::string& book_id) {
    const std::string path = WereadLocalPath(book_id);
    return !path.empty() && access(path.c_str(), R_OK) == 0;
}

bool WereadShelfMetaForPath(const std::string& path, std::string& title, std::string& author) {
    const std::string prefix = std::string(SD_PATH_WEREAD_BOOKS) + "/";
    if (path.size() <= prefix.size() || path.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    std::string book_id = path.substr(prefix.size());
    if (book_id.size() > 5 && book_id.compare(book_id.size() - 5, 5, ".epub") == 0) {
        book_id.resize(book_id.size() - 5);
    }
    if (!IsSafeBookId(book_id)) {
        return false;
    }
    for (const auto& book : WereadBooksSnapshot()) {
        if (book.book_id != book_id) {
            continue;
        }
        if (!book.title.empty()) {
            title = book.title;
        }
        if (!book.author.empty()) {
            author = book.author;
        }
        return !title.empty();
    }
    return false;
}

std::string WereadCoverPath(const std::string& book_id) {
    return SafeCoverPath(book_id);
}

uint32_t WereadCoverRevision() {
    return s_cover_revision.load(std::memory_order_acquire);
}

uint32_t WereadCoverDoneRevision() {
    return s_cover_done_revision.load(std::memory_order_acquire);
}

void WereadRefreshShelfAsync(bool refresh_remote) {
    bool expected = false;
    if (!s_shelf_task_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_shelf_syncing = true;
    }
    if (!SpawnBackground("weread_shelf", [refresh_remote]() { RefreshShelfWorker(refresh_remote); })) {
        s_shelf_task_active.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lock(s_mutex);
        s_shelf_syncing = false;
    }
}

void WereadAutoSyncIfStale() {
    WereadEnsureLoaded();
    bool need = false;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        const int64_t now = esp_timer_get_time();
        if (!s_shelf_task_active.load(std::memory_order_acquire) &&
            (s_last_auto_sync_us == 0 || now - s_last_auto_sync_us > kShelfTtlUs)) {
            s_last_auto_sync_us = now;
            need = true;
        }
    }
    if (need) {
        WereadRefreshShelfAsync(false);
    }
}

void WereadLoginStartAsync() {
    const uint32_t generation = s_login_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (!SpawnBackground("weread_login", [generation]() { LoginWorker(generation); })) {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_login = {};
        s_login.state = WereadLoginState::kError;
        s_login.message = "内存不足，无法开始登录";
    }
}

void WereadLoginCancel() {
    s_login_generation.fetch_add(1, std::memory_order_acq_rel);
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_login.state == WereadLoginState::kStarting || s_login.state == WereadLoginState::kWaiting ||
        s_login.state == WereadLoginState::kScanned) {
        s_login.state = WereadLoginState::kIdle;
        s_login.message.clear();
    }
}

bool WereadStartDownloadAsync(const std::string& book_id) {
    if (!IsSafeBookId(book_id)) {
        return false;
    }
    bool expected = false;
    if (!s_transfer_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return false;
    }
    s_pause_request.store(false, std::memory_order_release);
    std::string title;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_transfer = {};
        s_transfer.book_id = book_id;
        s_transfer.state = WereadTransferState::kPreparing;
        s_transfer.progress = 0;
        s_transfer.message = "请求 NAS 准备";
        s_transfer_book_id = book_id;
        for (const auto& book : s_books) {
            if (book.book_id == book_id) {
                title = book.title;
                break;
            }
        }
        s_transfer.title = title;
    }
    if (!SpawnBackground("weread_download", [book_id]() { DownloadWorker(book_id); })) {
        s_transfer_active.store(false, std::memory_order_release);
        SetTransfer(WereadTransferState::kFailed, 0, "内存不足，无法开始下载");
        return false;
    }
    return true;
}

bool WereadPauseDownload() {
    if (!s_transfer_active.load(std::memory_order_acquire)) {
        return false;
    }
    s_pause_request.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(s_gate_mutex);
    if (s_active_gate != nullptr) {
        s_active_gate->RequestCancel();
    }
    SetTransfer(WereadTransferState::kPreparing, WereadTransferSnapshotGet().progress, "正在暂停…");
    return true;
}

bool WereadDeleteLocal(const std::string& book_id) {
    const std::string path = WereadLocalPath(book_id);
    if (path.empty()) {
        return false;
    }
    DeleteBookCoverSidecar(path.c_str());
    const bool removed = unlink(path.c_str()) == 0;
    InvalidateBookLibraryCache();
    std::lock_guard<std::mutex> lock(s_mutex);
    UpdateLocalFlagsLocked();
    return removed;
}

void WereadClearTransfer() {
    if (s_transfer_active.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_transfer.state == WereadTransferState::kDone || s_transfer.state == WereadTransferState::kFailed) {
        s_transfer = {};
    }
}

// ------------------------------------------------------------------- 书城（公开）

void WereadStoreLoadChannelsAsync() {
    bool expected = false;
    if (!s_store_channels_task_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    if (!SpawnBackground("wr_channels", StoreChannelsWorker)) {
        s_store_channels_task_active.store(false, std::memory_order_release);
    }
}

std::vector<WereadStoreChannel> WereadStoreChannelsSnapshot() {
    std::lock_guard<std::mutex> lock(s_store_mutex);
    return s_store_channels;
}

std::vector<WereadStoreChannel> WereadStoreRankingsSnapshot() {
    std::lock_guard<std::mutex> lock(s_store_mutex);
    return s_store_rankings;
}

std::vector<WereadStoreChannel> WereadStoreCategoriesSnapshot() {
    std::lock_guard<std::mutex> lock(s_store_mutex);
    return s_store_categories;
}

uint32_t WereadStoreChannelsRevision() {
    std::lock_guard<std::mutex> lock(s_store_mutex);
    return s_store_channels_revision;
}

void WereadStoreLoadHotAsync() {
    bool expected = false;
    if (!s_store_hot_task_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    if (!SpawnBackground("wr_hot", StoreHotWordsWorker)) {
        s_store_hot_task_active.store(false, std::memory_order_release);
    }
}

std::vector<std::string> WereadStoreHotWordsSnapshot() {
    std::lock_guard<std::mutex> lock(s_store_mutex);
    return s_store_hot_words;
}

uint32_t WereadStoreHotRevision() {
    std::lock_guard<std::mutex> lock(s_store_mutex);
    return s_store_hot_revision;
}

void WereadStoreAddToShelfAsync(const std::string& book_id) {
    if (book_id.empty()) {
        return;
    }
    bool expected = false;
    if (!s_shelf_add_task_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(s_store_mutex);
        s_shelf_add = {};
        s_shelf_add.book_id = book_id;
        s_shelf_add.busy = true;
        s_shelf_add_revision++;
    }
    if (!SpawnBackground("wr_shelfadd", [book_id]() { ShelfAddWorker(book_id); })) {
        s_shelf_add_task_active.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lock(s_store_mutex);
        s_shelf_add.busy = false;
        s_shelf_add.failed = true;
        s_shelf_add.error = "内存不足，无法加入书架";
        s_shelf_add_revision++;
    }
}

WereadShelfAddSnapshot WereadShelfAddSnapshotGet() {
    std::lock_guard<std::mutex> lock(s_store_mutex);
    return s_shelf_add;
}

uint32_t WereadShelfAddRevision() {
    std::lock_guard<std::mutex> lock(s_store_mutex);
    return s_shelf_add_revision;
}

void WereadStoreClearShelfAdd() {
    std::lock_guard<std::mutex> lock(s_store_mutex);
    if (!s_shelf_add.book_id.empty() && !s_shelf_add.busy) {
        s_shelf_add = {};
        s_shelf_add_revision++;
    }
}

void WereadStoreRequestPhoneQrAsync() {
    bool expected = false;
    if (!s_phone_qr_task_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(s_store_mutex);
        s_phone_qr = {};
        s_phone_qr.loading = true;
        s_phone_qr_revision++;
    }
    if (!SpawnBackground("wr_phoneqr", PhoneQrWorker)) {
        s_phone_qr_task_active.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lock(s_store_mutex);
        s_phone_qr.loading = false;
        s_phone_qr.error = "内存不足，无法生成二维码";
        s_phone_qr_revision++;
    }
}

WereadPhoneQrSnapshot WereadStorePhoneQrSnapshotGet() {
    std::lock_guard<std::mutex> lock(s_store_mutex);
    return s_phone_qr;
}

uint32_t WereadStorePhoneQrRevision() {
    std::lock_guard<std::mutex> lock(s_store_mutex);
    return s_phone_qr_revision;
}

void WereadStoreLoadAsync(const std::string& channel, bool append) {
    bool expected = false;
    if (!s_store_task_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    const std::string ch = channel.empty() ? std::string("all") : channel;
    int start_index = 0;
    {
        std::lock_guard<std::mutex> lock(s_store_mutex);
        if (append && s_store.mode == "list" && s_store.channel == ch && s_store.has_more) {
            start_index = s_store.next_max_index;
        } else {
            append = false;
        }
        s_store.loading = true;
        s_store.error.clear();
        if (!append) {
            s_store = {};
            s_store.mode = "list";
            s_store.channel = ch;
        }
        s_store.loading = true;
        s_store_revision++;
    }
    if (!SpawnBackground("wr_store", [ch, append, start_index]() { StoreListWorker(ch, append, start_index); })) {
        s_store_task_active.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lock(s_store_mutex);
        s_store.loading = false;
        s_store.error = "内存不足，无法加载书城";
        s_store_revision++;
    }
}

void WereadStoreSearchAsync(const std::string& keyword) {
    bool expected = false;
    if (!s_store_task_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    const std::string kw = keyword;
    if (kw.empty()) {
        s_store_task_active.store(false, std::memory_order_release);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(s_store_mutex);
        s_store.loading = true;
        s_store.error.clear();
        s_store.mode = "search";
        s_store.keyword = kw;
        s_store.books.clear();
        s_store_revision++;
    }
    if (!SpawnBackground("wr_search", [kw]() { StoreSearchWorker(kw); })) {
        s_store_task_active.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lock(s_store_mutex);
        s_store.loading = false;
        s_store.error = "内存不足，无法搜索";
        s_store_revision++;
    }
}

WereadStoreSnapshot WereadStoreSnapshotGet() {
    std::lock_guard<std::mutex> lock(s_store_mutex);
    return s_store;
}

uint32_t WereadStoreRevision() {
    std::lock_guard<std::mutex> lock(s_store_mutex);
    return s_store_revision;
}

void WereadStoreFetchCoversAsync() {
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lock(s_store_mutex);
        ids.reserve(s_store.books.size());
        for (const auto& book : s_store.books) {
            if (!book.book_id.empty()) {
                ids.push_back(book.book_id);
            }
        }
    }
    if (ids.empty()) {
        return;
    }
    QueueCoversAsync(ids);
}

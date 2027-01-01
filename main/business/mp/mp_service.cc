#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_log.h>

#include "mp_service.h"
#include "assets/lang_config.h"
#include "boards/common/board/board.h"
#include "boards/common/storage/sd_access.h"
#include "infra/network/endpoints/cloudzao_endpoints.h"
#include "infra/network/http/api_http.h"
#include "infra/storage/file_write.h"
#include "infra/storage/sd_paths.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "Mp";
static constexpr size_t kMaxAccountsBytes = 64 * 1024;
static constexpr size_t kMaxArticlesBytes = 64 * 1024;
static constexpr size_t kMaxContentBytes = 384 * 1024;
static constexpr int kHttpTimeoutMs = 15000;

// ------------------------------ PSRAM cJSON ------------------------------

static void* PsramMalloc(size_t size) {
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void PsramFree(void* ptr) {
    heap_caps_free(ptr);
}

static cJSON_Hooks s_psram_hooks = {PsramMalloc, PsramFree};

// cJSON 分配钩子是全局状态：解析必须串行。互斥锁必须所有模板实例共用一份，
// 不能放在函数内 static（每个 lambda 实例会各有一把锁）。
static std::mutex s_json_mu;

template <typename Fn>
static bool ParseJsonPsram(const char* data, size_t len, Fn&& fn) {
    if (data == nullptr || len == 0) {
        return false;
    }
    std::lock_guard<std::mutex> json_lock(s_json_mu);
    cJSON_InitHooks(&s_psram_hooks);
    cJSON* root = cJSON_ParseWithLengthOpts(data, len + 1, nullptr, true);
    bool ok = false;
    if (root != nullptr) {
        ok = fn(root);
        cJSON_Delete(root);
    }
    cJSON_InitHooks(nullptr);
    return ok;
}

// ------------------------------ text helpers ------------------------------

static void CopyText(char* dst, size_t cap, const char* src) {
    if (dst == nullptr || cap == 0) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    size_t len = std::strlen(src);
    if (len >= cap) {
        len = cap - 1;
        while (len > 0 && (static_cast<unsigned char>(src[len]) & 0xC0) == 0x80) {
            --len;
        }
    }
    std::memcpy(dst, src, len);
    dst[len] = '\0';
}

static void SetError(char* dst, size_t size, const char* text) {
    if (dst == nullptr || size == 0) {
        return;
    }
    std::strncpy(dst, text != nullptr ? text : "", size - 1);
    dst[size - 1] = '\0';
}

static const char* Str(const cJSON* parent, const char* key) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(parent, key);
    return cJSON_IsString(item) ? item->valuestring : nullptr;
}

static std::string TruncUtf8(const char* text, size_t max_bytes) {
    if (text == nullptr) {
        return {};
    }
    const size_t len = std::strlen(text);
    if (len <= max_bytes) {
        return std::string(text, len);
    }
    size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) {
        --cut;
    }
    return std::string(text, cut);
}

static std::string TextOf(const cJSON* parent, const char* key, size_t max_bytes, const char* fallback = "") {
    const char* text = Str(parent, key);
    return text != nullptr ? TruncUtf8(text, max_bytes) : std::string(fallback);
}

static uint32_t NumOf(const cJSON* parent, const char* key) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(parent, key);
    if (!cJSON_IsNumber(item) || item->valuedouble <= 0) {
        return 0;
    }
    return static_cast<uint32_t>(item->valuedouble);
}

// ------------------------------ id validation ------------------------------
// mp_id / reviewId 会拼进 SD 路径与 URL，严格校验字符集，避免路径穿越。

static bool IsSafeMpId(const char* id) {
    if (id == nullptr || std::strlen(id) < 11 || std::strlen(id) >= 24) {
        return false;
    }
    if (std::strncmp(id, "MP_WXS_", 7) != 0) {
        return false;
    }
    for (const char* p = id + 7; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') {
            return false;
        }
    }
    return true;
}

static bool IsSafeArticleId(const char* id) {
    if (id == nullptr) {
        return false;
    }
    const size_t len = std::strlen(id);
    if (len < 16 || len >= 128 || std::strncmp(id, "MP_WXS_", 7) != 0) {
        return false;
    }
    bool seen_second_underscore = false;
    for (size_t i = 7; i < len; ++i) {
        const char c = id[i];
        if (c == '_') {
            seen_second_underscore = true;
            continue;
        }
        const bool digit = c >= '0' && c <= '9';
        const bool alpha = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (!digit && !alpha && c != '-') {
            return false;
        }
        if (!seen_second_underscore && !digit) {
            return false;  // 第二段必须是纯数字的 biz id
        }
    }
    return seen_second_underscore;
}

// ------------------------------ SD helpers ------------------------------

static bool ReadFileBytes(const char* path, size_t max_bytes, std::string& out) {
    SdAccessTransaction access;
    if (!access) {
        return false;
    }
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(path, "rb"), std::fclose);
    if (!file) {
        return false;
    }
    if (std::fseek(file.get(), 0, SEEK_END) != 0) {
        return false;
    }
    const long size = std::ftell(file.get());
    if (size <= 0 || static_cast<size_t>(size) > max_bytes) {
        return false;
    }
    if (std::fseek(file.get(), 0, SEEK_SET) != 0) {
        return false;
    }
    out.resize(static_cast<size_t>(size));
    return std::fread(out.data(), 1, out.size(), file.get()) == out.size();
}

static bool WriteSdFile(const char* dir, const char* path, const std::string& body) {
    SdAccessTransaction access;
    if (!access || SdEnsureDirectory(dir) != 1) {
        return false;
    }
    return WriteFileAtomic(path, reinterpret_cast<const uint8_t*>(body.data()), body.size());
}

// ------------------------------ envelope ------------------------------

struct Envelope {
    int code = 0;
    int retry_after = 0;
    const char* msg = nullptr;
    const cJSON* data = nullptr;
};

static bool ReadEnvelope(const cJSON* root, Envelope& env) {
    if (!cJSON_IsObject(root)) {
        return false;
    }
    const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
    env.code = cJSON_IsNumber(code) ? code->valueint : 0;
    const cJSON* msg = cJSON_GetObjectItemCaseSensitive(root, "msg");
    env.msg = cJSON_IsString(msg) ? msg->valuestring : nullptr;
    const cJSON* ra = cJSON_GetObjectItemCaseSensitive(root, "retry_after");
    env.retry_after = cJSON_IsNumber(ra) ? std::max(0, ra->valueint) : 0;
    env.data = cJSON_GetObjectItemCaseSensitive(root, "data");
    return true;
}

// ------------------------------ snapshots ------------------------------

static std::mutex s_accounts_mu;
static MpAccountsPtr s_accounts;
static std::atomic<uint32_t> s_accounts_rev{0};
static std::atomic<bool> s_accounts_busy{false};
static bool s_accounts_cache_attempted = false;

static MpAccountsPtr MakeAccounts() {
    void* mem = heap_caps_calloc(1, sizeof(MpAccounts), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (mem == nullptr) {
        return nullptr;
    }
    auto* ptr = new (mem) MpAccounts;
    return MpAccountsPtr(ptr, [](const MpAccounts* p) { heap_caps_free(const_cast<MpAccounts*>(p)); });
}

static MpArticleListPtr MakeArticleList() {
    void* mem = heap_caps_calloc(1, sizeof(MpArticleList), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (mem == nullptr) {
        return nullptr;
    }
    auto* ptr = new (mem) MpArticleList;
    return MpArticleListPtr(ptr, [](const MpArticleList* p) { heap_caps_free(const_cast<MpArticleList*>(p)); });
}

static void PublishAccounts(MpAccountsPtr next) {
    {
        std::lock_guard<std::mutex> lock(s_accounts_mu);
        s_accounts = std::move(next);
    }
    s_accounts_rev.fetch_add(1, std::memory_order_release);
}

MpAccountsPtr MpAccountsSnapshot() {
    std::lock_guard<std::mutex> lock(s_accounts_mu);
    return s_accounts;
}

uint32_t MpAccountsRevision() {
    return s_accounts_rev.load(std::memory_order_acquire);
}

bool MpAccountsBusy() {
    return s_accounts_busy.load(std::memory_order_acquire);
}

// ------------------------------ network ------------------------------

struct HttpResult {
    bool ok = false;
    int status = 0;
    std::string body;
    char error[96] = {};
};

static HttpResult HttpGet(const std::string& url) {
    HttpResult r;
    if (!Board::GetInstance().EnsureNetworkReady()) {
        SetError(r.error, sizeof(r.error), LangString_TASK_NET_NOT_READY);
        return r;
    }
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        SetError(r.error, sizeof(r.error), LangString_TASK_NO_NETWORK);
        return r;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        SetError(r.error, sizeof(r.error), LangString_TASK_CONN_FAIL);
        return r;
    }
    http->SetTimeout(kHttpTimeoutMs);
    ApiApplyCommonHeaders(http);
    if (!http->Open("GET", url.c_str())) {
        SetError(r.error, sizeof(r.error), LangString_TASK_REQUEST_FAIL);
        return r;
    }
    r.status = http->GetStatusCode();
    r.body = http->ReadAll();
    http->Close();
    r.ok = true;
    return r;
}

struct FailureInfo {
    int app_code = 0;
    int retry_after = 0;
    char error[96] = {};
};

static FailureInfo ClassifyFailure(int status, const std::string& body) {
    FailureInfo info;
    info.app_code = status;
    std::string msg;
    ParseJsonPsram(body.data(), body.size(), [&](const cJSON* root) {
        Envelope env;
        if (!ReadEnvelope(root, env)) {
            return false;
        }
        if (env.code != 0) {
            info.app_code = env.code;
        }
        info.retry_after = env.retry_after;
        if (env.msg != nullptr && env.msg[0] != '\0') {
            msg = env.msg;
        }
        return true;
    });
    if (msg.empty()) {
        if (info.app_code == 429) {
            msg = "微信读书风控冷却中";
        } else if (info.app_code == 401) {
            msg = "微信读书登录已失效";
        } else if (info.app_code == 404) {
            msg = "内容不存在";
        } else {
            msg = "请求失败";
        }
    }
    SetError(info.error, sizeof(info.error), msg.c_str());
    return info;
}

static void FillFailure(const FailureInfo& info, int status, bool& ok, int& http_status, int& app_code,
                        int& retry_after, char* error, size_t error_size) {
    ok = false;
    http_status = status;
    app_code = info.app_code;
    retry_after = info.retry_after;
    SetError(error, error_size, info.error);
}

// ------------------------------ parsing ------------------------------

static bool ParseAccountsData(const cJSON* data, MpAccounts& out) {
    if (!cJSON_IsObject(data)) {
        return false;
    }
    const cJSON* arr = cJSON_GetObjectItemCaseSensitive(data, "accounts");
    if (!cJSON_IsArray(arr)) {
        return false;
    }
    uint16_t count = 0;
    const cJSON* node = nullptr;
    cJSON_ArrayForEach(node, arr) {
        if (count >= kMpMaxAccounts) {
            break;
        }
        if (!cJSON_IsObject(node)) {
            continue;
        }
        const char* id = Str(node, "mp_id");
        if (!IsSafeMpId(id)) {
            continue;
        }
        const cJSON* sub = cJSON_GetObjectItemCaseSensitive(node, "subscribed");
        if (cJSON_IsBool(sub) && !cJSON_IsTrue(sub)) {
            continue;
        }
        auto& acc = out.items[count];
        std::memset(&acc, 0, sizeof(acc));
        CopyText(acc.mp_id, sizeof(acc.mp_id), id);
        CopyText(acc.name, sizeof(acc.name), Str(node, "name"));
        if (acc.name[0] == '\0') {
            CopyText(acc.name, sizeof(acc.name), id);
        }
        CopyText(acc.cover_url, sizeof(acc.cover_url), Str(node, "cover_url"));
        CopyText(acc.last_title, sizeof(acc.last_title), Str(node, "last_article_title"));
        acc.article_count = NumOf(node, "article_count");
        acc.last_article_at = NumOf(node, "last_article_at");
        acc.last_sync_at = NumOf(node, "last_sync_at");
        acc.subscribed = 1;
        const cJSON* en = cJSON_GetObjectItemCaseSensitive(node, "enabled");
        acc.enabled = (cJSON_IsBool(en) && !cJSON_IsTrue(en)) ? 0 : 1;
        ++count;
    }
    out.count = count;
    out.cooldown_until = NumOf(data, "cooldown_until");
    out.last_sync_at = NumOf(data, "last_sync_at");
    const cJSON* syncing = cJSON_GetObjectItemCaseSensitive(data, "syncing");
    out.syncing = (cJSON_IsBool(syncing) && cJSON_IsTrue(syncing)) ? 1 : 0;
    out.loaded = 1;
    return true;
}

static bool ParseAccountsDoc(const std::string& body, MpAccounts& out) {
    return ParseJsonPsram(body.data(), body.size(), [&out](const cJSON* root) {
        Envelope env;
        if (!ReadEnvelope(root, env) || env.code != 0) {
            return false;
        }
        return ParseAccountsData(env.data, out);
    });
}

static bool ParseArticlesData(const cJSON* data, MpArticleList& out) {
    if (!cJSON_IsObject(data)) {
        return false;
    }
    const cJSON* arr = cJSON_GetObjectItemCaseSensitive(data, "articles");
    if (!cJSON_IsArray(arr)) {
        return false;
    }
    CopyText(out.mp_id, sizeof(out.mp_id), Str(data, "mp_id"));
    CopyText(out.name, sizeof(out.name), Str(data, "name"));
    out.synced_at = NumOf(data, "synced_at");
    const uint32_t total = NumOf(data, "total");
    out.total = static_cast<uint16_t>(std::min<uint32_t>(total, 9999));
    uint16_t count = 0;
    const cJSON* node = nullptr;
    cJSON_ArrayForEach(node, arr) {
        if (count >= kMpMaxArticles) {
            break;
        }
        if (!cJSON_IsObject(node)) {
            continue;
        }
        const char* id = Str(node, "id");
        const char* title = Str(node, "title");
        if (!IsSafeArticleId(id) || title == nullptr || title[0] == '\0') {
            continue;
        }
        auto& art = out.items[count];
        std::memset(&art, 0, sizeof(art));
        CopyText(art.id, sizeof(art.id), id);
        CopyText(art.title, sizeof(art.title), title);
        CopyText(art.cover_url, sizeof(art.cover_url), Str(node, "cover"));
        art.published_at = NumOf(node, "published_at");
        art.read_num = NumOf(node, "read_num");
        art.like_num = NumOf(node, "like_num");
        ++count;
    }
    out.count = count;
    if (out.total < count) {
        out.total = count;
    }
    return true;
}

static bool ParseArticlesDoc(const std::string& body, MpArticleList& out) {
    return ParseJsonPsram(body.data(), body.size(), [&out](const cJSON* root) {
        Envelope env;
        if (!ReadEnvelope(root, env) || env.code != 0) {
            return false;
        }
        return ParseArticlesData(env.data, out);
    });
}

static bool ParseImage(const cJSON* node, NewsImage& out) {
    if (!cJSON_IsObject(node)) {
        return false;
    }
    const char* url = Str(node, "url");
    if (url == nullptr || url[0] == '\0') {
        return false;
    }
    out.url = TruncUtf8(url, 512);
    const cJSON* w = cJSON_GetObjectItemCaseSensitive(node, "w");
    const cJSON* h = cJSON_GetObjectItemCaseSensitive(node, "h");
    out.w = cJSON_IsNumber(w) ? std::clamp(w->valueint, 0, 4096) : 0;
    out.h = cJSON_IsNumber(h) ? std::clamp(h->valueint, 0, 4096) : 0;
    return true;
}

static bool ParseBlock(const cJSON* node, NewsBlock& out, size_t& image_count) {
    if (!cJSON_IsObject(node)) {
        return false;
    }
    const std::string type = TextOf(node, "type", 16);
    if (type == "paragraph" || type == "p" || type == "heading" || type == "h" || type == "quote") {
        const bool para = type == "paragraph" || type == "p";
        const bool quote = type == "quote";
        out.type = para ? NewsBlockType::Paragraph : (quote ? NewsBlockType::Quote : NewsBlockType::Heading);
        out.text = TextOf(node, "text", para ? 2400 : (quote ? 800 : 240));
        return !out.text.empty();
    }
    if (type == "list" || type == "li") {
        const cJSON* items = cJSON_GetObjectItemCaseSensitive(node, "items");
        if (!cJSON_IsArray(items)) {
            return false;
        }
        out.type = NewsBlockType::List;
        const cJSON* entry = nullptr;
        cJSON_ArrayForEach(entry, items) {
            if (out.items.size() >= 12) {
                break;
            }
            if (cJSON_IsString(entry) && entry->valuestring != nullptr) {
                std::string value = TruncUtf8(entry->valuestring, 360);
                if (!value.empty()) {
                    out.items.push_back(std::move(value));
                }
            }
        }
        return !out.items.empty();
    }
    if (type == "image") {
        if (image_count >= kMpMaxImages) {
            return false;
        }
        const cJSON* img = cJSON_GetObjectItemCaseSensitive(node, "image");
        if (!ParseImage(cJSON_IsObject(img) ? img : node, out.image)) {
            return false;
        }
        out.type = NewsBlockType::Image;
        out.caption = TextOf(node, "caption", 160);
        ++image_count;
        return true;
    }
    return false;
}

static bool ParseContentData(const cJSON* data, MpContent& out) {
    if (!cJSON_IsObject(data)) {
        return false;
    }
    out.id = TextOf(data, "id", 128);
    out.mp_id = TextOf(data, "mp_id", 32);
    out.mp_name = TextOf(data, "mp_name", 64);
    out.title = TextOf(data, "title", 160);
    out.cover_url = TextOf(data, "cover", 400);
    out.source_url = TextOf(data, "source_url", 400);
    out.published_at = NumOf(data, "published_at");
    const cJSON* blocks = cJSON_GetObjectItemCaseSensitive(data, "blocks");
    if (!cJSON_IsArray(blocks)) {
        return false;
    }
    out.blocks.clear();
    size_t image_count = 0;
    const cJSON* block = nullptr;
    cJSON_ArrayForEach(block, blocks) {
        if (out.blocks.size() >= kMpMaxBlocks) {
            break;
        }
        NewsBlock parsed;
        if (ParseBlock(block, parsed, image_count)) {
            out.blocks.push_back(std::move(parsed));
        }
    }
    return !out.blocks.empty();
}

static bool ParseContentDoc(const std::string& body, MpContent& out) {
    return ParseJsonPsram(body.data(), body.size(), [&out](const cJSON* root) {
        Envelope env;
        if (!ReadEnvelope(root, env) || env.code != 0) {
            return false;
        }
        return ParseContentData(env.data, out);
    });
}

// ------------------------------ accounts service ------------------------------

void MpAccountsLoadCache() {
    {
        std::lock_guard<std::mutex> lock(s_accounts_mu);
        if (s_accounts != nullptr || s_accounts_cache_attempted) {
            return;
        }
        s_accounts_cache_attempted = true;
    }
    std::string body;
    if (!ReadFileBytes(SD_PATH_MP_ACCOUNTS, kMaxAccountsBytes, body)) {
        return;
    }
    auto snap = MakeAccounts();
    if (snap == nullptr) {
        return;
    }
    auto* raw = const_cast<MpAccounts*>(snap.get());
    if (!ParseAccountsDoc(body, *raw)) {
        ESP_LOGW(TAG, "accounts cache parse failed");
        return;
    }
    ESP_LOGI(TAG, "accounts cache loaded count=%u cooldown=%u", static_cast<unsigned>(raw->count),
             static_cast<unsigned>(raw->cooldown_until));
    PublishAccounts(std::move(snap));
}

static void AccountsWorker(MpAccountsRequest state) {
    struct Finish {
        MpAccountsRequest& st;
        ~Finish() {
            s_accounts_busy.store(false, std::memory_order_release);
            st->completed.store(true, std::memory_order_release);
        }
    } finish{state};

    PowerNeedHold hold(PowerNeed::OtaDownload);
    const HttpResult res = HttpGet(std::string(cloudzao_host) + "/api/mp/accounts");
    if (!res.ok) {
        SetError(state->error, sizeof(state->error), res.error);
        return;
    }
    if (res.status != 200) {
        const FailureInfo info = ClassifyFailure(res.status, res.body);
        FillFailure(info, res.status, state->ok, state->http_status, state->app_code, state->retry_after,
                    state->error, sizeof(state->error));
        ESP_LOGW(TAG, "accounts http=%d app=%d msg=%s", res.status, state->app_code, state->error);
        return;
    }
    auto snap = MakeAccounts();
    if (snap == nullptr) {
        SetError(state->error, sizeof(state->error), LangString_TASK_PARSE_FAIL);
        return;
    }
    auto* raw = const_cast<MpAccounts*>(snap.get());
    if (!ParseAccountsDoc(res.body, *raw)) {
        SetError(state->error, sizeof(state->error), LangString_TASK_PARSE_FAIL);
        return;
    }
    const uint16_t count = raw->count;
    const uint32_t cooldown = raw->cooldown_until;
    PublishAccounts(std::move(snap));
    if (!WriteSdFile(SD_PATH_MP, SD_PATH_MP_ACCOUNTS, res.body)) {
        ESP_LOGW(TAG, "accounts cache write failed");
    }
    state->ok = true;
    ESP_LOGI(TAG, "accounts refreshed count=%u cooldown=%u bytes=%u", static_cast<unsigned>(count),
             static_cast<unsigned>(cooldown), static_cast<unsigned>(res.body.size()));
}

MpAccountsRequest MpAccountsRefresh() {
    if (s_accounts_busy.exchange(true, std::memory_order_acq_rel)) {
        return nullptr;
    }
    try {
        auto state = std::make_shared<MpAccountsState>();
        if (TaskExecutor::Schedule([state] { AccountsWorker(state); }, TaskDomain::NetworkIo)) {
            return state;
        }
    } catch (const std::bad_alloc&) {
    }
    s_accounts_busy.store(false, std::memory_order_release);
    return nullptr;
}

// ------------------------------ article list ------------------------------

static void ArticlesWorker(MpArticleListRequest state, std::string mp_id, bool force) {
    struct Finish {
        MpArticleListRequest& st;
        ~Finish() { st->completed.store(true, std::memory_order_release); }
    } finish{state};

    PowerNeedHold hold(PowerNeed::OtaDownload);
    char path[128];
    std::snprintf(path, sizeof(path), SD_PATH_MP_ARTICLES "/%s.json", mp_id.c_str());

    if (!force) {
        std::string cached;
        if (ReadFileBytes(path, kMaxArticlesBytes, cached)) {
            auto list = MakeArticleList();
            if (list != nullptr && ParseArticlesDoc(cached, *const_cast<MpArticleList*>(list.get()))) {
                state->list = std::move(list);
                state->ok = true;
                ESP_LOGI(TAG, "articles cache hit mp=%s count=%u", mp_id.c_str(),
                         static_cast<unsigned>(state->list->count));
                return;
            }
        }
    }

    const HttpResult res = HttpGet(std::string(cloudzao_host) + "/api/mp/accounts/" + mp_id + "/articles?limit=50");
    if (!res.ok) {
        SetError(state->error, sizeof(state->error), res.error);
        return;
    }
    if (res.status != 200) {
        const FailureInfo info = ClassifyFailure(res.status, res.body);
        FillFailure(info, res.status, state->ok, state->http_status, state->app_code, state->retry_after,
                    state->error, sizeof(state->error));
        ESP_LOGW(TAG, "articles http=%d app=%d msg=%s", res.status, state->app_code, state->error);
        return;
    }
    auto list = MakeArticleList();
    if (list == nullptr || !ParseArticlesDoc(res.body, *const_cast<MpArticleList*>(list.get()))) {
        SetError(state->error, sizeof(state->error), LangString_TASK_PARSE_FAIL);
        return;
    }
    const uint16_t count = list->count;
    state->list = std::move(list);
    state->ok = true;
    if (!WriteSdFile(SD_PATH_MP_ARTICLES, path, res.body)) {
        ESP_LOGW(TAG, "articles cache write failed mp=%s", mp_id.c_str());
    }
    ESP_LOGI(TAG, "articles loaded mp=%s count=%u", mp_id.c_str(), static_cast<unsigned>(count));
}

MpArticleListRequest MpArticlesLoad(const char* mp_id, bool force_network) {
    if (!IsSafeMpId(mp_id)) {
        return nullptr;
    }
    try {
        auto state = std::make_shared<MpArticleListState>();
        CopyText(state->mp_id, sizeof(state->mp_id), mp_id);
        const std::string id = mp_id;
        if (!TaskExecutor::Schedule([state, id, force_network] { ArticlesWorker(state, id, force_network); },
                                    TaskDomain::NetworkIo)) {
            return nullptr;
        }
        return state;
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

// ------------------------------ content ------------------------------

static void ContentWorker(MpContentRequest state, std::string id) {
    struct Finish {
        MpContentRequest& st;
        ~Finish() { st->completed.store(true, std::memory_order_release); }
    } finish{state};

    PowerNeedHold hold(PowerNeed::OtaDownload);
    char path[256];
    std::snprintf(path, sizeof(path), SD_PATH_MP_CONTENT "/%s.json", id.c_str());

    std::string body;
    bool from_cache = ReadFileBytes(path, kMaxContentBytes, body);
    if (from_cache) {
        auto content = std::make_shared<MpContent>();
        if (content != nullptr && ParseContentDoc(body, *content)) {
            state->content = std::move(content);
            state->ok = true;
            ESP_LOGI(TAG, "content cache hit id=%s blocks=%u", id.c_str(),
                     static_cast<unsigned>(state->content->blocks.size()));
            return;
        }
        body.clear();
    }

    const HttpResult res = HttpGet(std::string(cloudzao_host) + "/api/mp/articles/" + id);
    if (!res.ok) {
        SetError(state->error, sizeof(state->error), res.error);
        return;
    }
    if (res.status != 200) {
        const FailureInfo info = ClassifyFailure(res.status, res.body);
        FillFailure(info, res.status, state->ok, state->http_status, state->app_code, state->retry_after,
                    state->error, sizeof(state->error));
        ESP_LOGW(TAG, "content http=%d app=%d msg=%s", res.status, state->app_code, state->error);
        return;
    }
    if (res.body.size() > kMaxContentBytes) {
        SetError(state->error, sizeof(state->error), LangString_TASK_PARSE_FAIL);
        return;
    }
    auto content = std::make_shared<MpContent>();
    if (content == nullptr || !ParseContentDoc(res.body, *content)) {
        SetError(state->error, sizeof(state->error), LangString_TASK_PARSE_FAIL);
        return;
    }
    const size_t blocks = content->blocks.size();
    state->content = std::move(content);
    state->ok = true;
    if (!WriteSdFile(SD_PATH_MP_CONTENT, path, res.body)) {
        ESP_LOGW(TAG, "content cache write failed id=%s", id.c_str());
    }
    ESP_LOGI(TAG, "content loaded id=%s blocks=%u bytes=%u", id.c_str(), static_cast<unsigned>(blocks),
             static_cast<unsigned>(res.body.size()));
}

MpContentRequest MpContentLoad(const char* article_id) {
    if (!IsSafeArticleId(article_id)) {
        return nullptr;
    }
    try {
        auto state = std::make_shared<MpContentState>();
        CopyText(state->id, sizeof(state->id), article_id);
        const std::string id = article_id;
        if (!TaskExecutor::Schedule([state, id] { ContentWorker(state, id); }, TaskDomain::NetworkIo)) {
            return nullptr;
        }
        return state;
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

// ------------------------------ read state ------------------------------

static std::mutex s_read_mu;
static bool s_read_loaded = false;
static std::vector<std::string> s_read_ids;  // 最旧在前
static constexpr size_t kMaxReadIds = 300;

static void ReadIdsWriteLocked() {
    std::string out;
    out.reserve(s_read_ids.size() * 96);
    for (const auto& id : s_read_ids) {
        out += id;
        out += '\n';
    }
    if (!WriteSdFile(SD_PATH_MP, SD_PATH_MP_READ, out)) {
        ESP_LOGW(TAG, "read.json write failed");
    }
}

void MpReadEnsureLoaded() {
    std::lock_guard<std::mutex> lock(s_read_mu);
    if (s_read_loaded) {
        return;
    }
    s_read_loaded = true;
    SdAccessTransaction access;
    if (!access) {
        return;
    }
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(SD_PATH_MP_READ, "rb"), std::fclose);
    if (!file) {
        return;
    }
    char line[160];
    while (std::fgets(line, sizeof(line), file.get()) != nullptr) {
        size_t len = std::strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        if (IsSafeArticleId(line)) {
            s_read_ids.emplace_back(line);
        }
        if (s_read_ids.size() > kMaxReadIds) {
            s_read_ids.erase(s_read_ids.begin());
        }
    }
    ESP_LOGI(TAG, "read ids loaded count=%u", static_cast<unsigned>(s_read_ids.size()));
}

bool MpIsRead(const char* article_id) {
    if (article_id == nullptr || article_id[0] == '\0') {
        return false;
    }
    std::lock_guard<std::mutex> lock(s_read_mu);
    for (const auto& id : s_read_ids) {
        if (id == article_id) {
            return true;
        }
    }
    return false;
}

void MpMarkRead(const char* article_id) {
    if (!IsSafeArticleId(article_id)) {
        return;
    }
    std::lock_guard<std::mutex> lock(s_read_mu);
    for (const auto& id : s_read_ids) {
        if (id == article_id) {
            return;
        }
    }
    s_read_ids.emplace_back(article_id);
    if (s_read_ids.size() > kMaxReadIds) {
        s_read_ids.erase(s_read_ids.begin(), s_read_ids.begin() + (s_read_ids.size() - kMaxReadIds));
    }
    ReadIdsWriteLocked();
}

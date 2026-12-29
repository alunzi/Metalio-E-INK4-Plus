#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>

#include <cJSON.h>
#include <esp_heap_caps.h>

#include "news_service.h"
#include "assets/lang_config.h"
#include "boards/common/board/board.h"
#include "boards/common/storage/sd_access.h"
#include "infra/network/endpoints/cloudzao_endpoints.h"
#include "infra/network/http/api_http.h"
#include "infra/storage/file_write.h"
#include "infra/storage/sd_paths.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "News";
static constexpr size_t kMaxIndexBytes = 200 * 1024;
static constexpr size_t kMaxArticleBytes = 48 * 1024;
static constexpr size_t kMaxBlocks = 40;
static constexpr size_t kMaxImagesPerItem = 3;
static constexpr int kHttpTimeoutMs = 15000;

static std::mutex s_index_mu;
static NewsIndexPtr s_index;
static std::atomic<uint32_t> s_index_revision{0};
static std::atomic<bool> s_refresh_busy{false};
static bool s_cache_attempted = false;

static std::mutex s_article_mu;
static std::string s_article_pending;
static NewsArticlePtr s_article_current;
static std::atomic<bool> s_article_worker{false};

static void* PsramMalloc(size_t size) {
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void PsramFree(void* ptr) {
    heap_caps_free(ptr);
}

static cJSON_Hooks s_psram_hooks = {PsramMalloc, PsramFree};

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

// cJSON 的全局分配器临时切到 PSRAM：120~300 条索引的语法树远大于内部 RAM 余量，解析完立即切回。
template <typename Fn>
static bool ParseJsonPsram(const char* data, size_t len, Fn&& fn) {
    if (data == nullptr || len == 0) {
        return false;
    }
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

static NewsIndexPtr MakeIndex() {
    void* mem = heap_caps_calloc(1, sizeof(NewsIndex), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (mem == nullptr) {
        return nullptr;
    }
    auto* index = new (mem) NewsIndex;
    return NewsIndexPtr(index, [](const NewsIndex* p) { heap_caps_free(const_cast<NewsIndex*>(p)); });
}

// ------------------------------ index parsing ------------------------------

static bool ParseIndexItem(const cJSON* node, NewsIndexItem& out) {
    if (!cJSON_IsObject(node)) {
        return false;
    }
    const char* id = Str(node, "id");
    const char* title = Str(node, "title");
    if (id == nullptr || id[0] == '\0' || title == nullptr || title[0] == '\0') {
        return false;
    }
    CopyText(out.id, sizeof(out.id), id);
    CopyText(out.title, sizeof(out.title), title);
    CopyText(out.source, sizeof(out.source), Str(node, "source"));
    if (out.source[0] == '\0') {
        CopyText(out.source, sizeof(out.source), "网络");
    }
    CopyText(out.category, sizeof(out.category), Str(node, "category"));
    if (out.category[0] == '\0') {
        CopyText(out.category, sizeof(out.category), "要闻");
    }
    CopyText(out.published_at, sizeof(out.published_at), Str(node, "published_at"));
    CopyText(out.digest, sizeof(out.digest), Str(node, "digest"));
    const cJSON* read_min = cJSON_GetObjectItemCaseSensitive(node, "read_min");
    out.read_min =
        cJSON_IsNumber(read_min) ? static_cast<uint16_t>(std::clamp(read_min->valueint, 1, 99)) : 1;
    const cJSON* ai = cJSON_GetObjectItemCaseSensitive(node, "ai");
    out.ai = (cJSON_IsBool(ai) && cJSON_IsTrue(ai)) ? 1 : 0;
    const cJSON* thumb = cJSON_GetObjectItemCaseSensitive(node, "thumb");
    if (cJSON_IsObject(thumb)) {
        const char* url = Str(thumb, "url");
        if (url != nullptr && url[0] != '\0') {
            CopyText(out.thumb.url, sizeof(out.thumb.url), url);
            const cJSON* w = cJSON_GetObjectItemCaseSensitive(thumb, "w");
            const cJSON* h = cJSON_GetObjectItemCaseSensitive(thumb, "h");
            out.thumb.w = cJSON_IsNumber(w) ? static_cast<uint16_t>(std::clamp(w->valueint, 0, 4096)) : 0;
            out.thumb.h = cJSON_IsNumber(h) ? static_cast<uint16_t>(std::clamp(h->valueint, 0, 4096)) : 0;
        }
    }
    return true;
}

static bool ParseIndexRoot(const cJSON* root, NewsIndex& out) {
    if (!cJSON_IsObject(root)) {
        return false;
    }
    CopyText(out.date, sizeof(out.date), Str(root, "date"));
    CopyText(out.updated_at, sizeof(out.updated_at), Str(root, "updated_at"));

    uint8_t category_count = 0;
    const cJSON* categories = cJSON_GetObjectItemCaseSensitive(root, "categories");
    if (cJSON_IsArray(categories)) {
        const cJSON* node = nullptr;
        cJSON_ArrayForEach(node, categories) {
            if (category_count >= kNewsMaxCategories) {
                break;
            }
            if (!cJSON_IsObject(node)) {
                continue;
            }
            const char* name = Str(node, "name");
            if (name == nullptr || name[0] == '\0') {
                continue;
            }
            auto& slot = out.categories[category_count];
            CopyText(slot.name, sizeof(slot.name), name);
            const cJSON* count = cJSON_GetObjectItemCaseSensitive(node, "count");
            slot.count =
                cJSON_IsNumber(count) ? static_cast<uint16_t>(std::clamp(count->valueint, 0, 9999)) : 0;
            ++category_count;
        }
    }
    out.category_count = category_count;

    const cJSON* items = cJSON_GetObjectItemCaseSensitive(root, "items");
    if (!cJSON_IsArray(items)) {
        return false;
    }
    uint16_t count = 0;
    const cJSON* node = nullptr;
    cJSON_ArrayForEach(node, items) {
        if (count >= kNewsMaxIndexItems) {
            break;
        }
        std::memset(&out.items[count], 0, sizeof(out.items[count]));
        if (ParseIndexItem(node, out.items[count])) {
            ++count;
        }
    }
    out.count = count;
    out.total = count;
    return count > 0;
}

// ------------------------------ article parsing ------------------------------

static bool ParseImage(const cJSON* node, NewsImage& out) {
    if (!cJSON_IsObject(node)) {
        return false;
    }
    out.url = TextOf(node, "url", 512);
    if (out.url.empty()) {
        return false;
    }
    const cJSON* w = cJSON_GetObjectItemCaseSensitive(node, "w");
    const cJSON* h = cJSON_GetObjectItemCaseSensitive(node, "h");
    out.w = cJSON_IsNumber(w) ? w->valueint : 0;
    out.h = cJSON_IsNumber(h) ? h->valueint : 0;
    if (out.w < 0) out.w = 0;
    if (out.h < 0) out.h = 0;
    return true;
}

static bool ParseBlock(const cJSON* node, NewsBlock& out, size_t& image_count) {
    if (!cJSON_IsObject(node)) {
        return false;
    }
    const std::string type = TextOf(node, "type", 16);
    if (type == "p" || type == "h" || type == "quote") {
        const size_t limit = type == "p" ? 600 : (type == "h" ? 200 : 400);
        out.type = type == "p" ? NewsBlockType::Paragraph
                               : (type == "h" ? NewsBlockType::Heading : NewsBlockType::Quote);
        out.text = TextOf(node, "text", limit);
        return !out.text.empty();
    }
    if (type == "li") {
        const cJSON* items = cJSON_GetObjectItemCaseSensitive(node, "items");
        if (!cJSON_IsArray(items)) {
            return false;
        }
        out.type = NewsBlockType::List;
        const cJSON* entry = nullptr;
        cJSON_ArrayForEach(entry, items) {
            if (out.items.size() >= 5) {
                break;
            }
            if (cJSON_IsString(entry) && entry->valuestring != nullptr) {
                std::string value = TruncUtf8(entry->valuestring, 240);
                if (!value.empty()) {
                    out.items.push_back(std::move(value));
                }
            }
        }
        return !out.items.empty();
    }
    if (type == "image") {
        if (image_count >= kMaxImagesPerItem) {
            return false;
        }
        const char* url = Str(node, "url");
        if (url == nullptr || url[0] == '\0') {
            return false;
        }
        out.type = NewsBlockType::Image;
        out.image.url = TruncUtf8(url, 512);
        out.caption = TextOf(node, "caption", 160);
        ++image_count;
        return true;
    }
    return false;
}

static bool ParseArticleRoot(const cJSON* root, NewsItem& out) {
    out = {};
    if (!cJSON_IsObject(root)) {
        return false;
    }
    out.id = TextOf(root, "id", 32);
    out.title = TextOf(root, "title", 160);
    if (out.title.empty()) {
        return false;
    }
    out.source = TextOf(root, "source", 60, "网络");
    out.category = TextOf(root, "category", 30, "要闻");
    out.published_at = TextOf(root, "published_at", 40);
    out.url = TextOf(root, "url", 512);
    out.digest = TextOf(root, "digest", 400);
    const cJSON* read_min = cJSON_GetObjectItemCaseSensitive(root, "read_min");
    out.read_min = cJSON_IsNumber(read_min)
                       ? static_cast<uint8_t>(std::clamp(read_min->valueint, 1, 99))
                       : 1;
    ParseImage(cJSON_GetObjectItemCaseSensitive(root, "cover"), out.cover);
    const cJSON* blocks = cJSON_GetObjectItemCaseSensitive(root, "blocks");
    if (cJSON_IsArray(blocks)) {
        const cJSON* block = nullptr;
        size_t image_count = 0;
        cJSON_ArrayForEach(block, blocks) {
            if (out.blocks.size() >= kMaxBlocks) {
                break;
            }
            NewsBlock parsed;
            if (ParseBlock(block, parsed, image_count)) {
                out.blocks.push_back(std::move(parsed));
            }
        }
    }
    return !out.blocks.empty() || !out.digest.empty();
}

static bool ParseArticleBytes(const char* data, size_t len, NewsItem& out) {
    if (data == nullptr || len == 0 || len > kMaxArticleBytes) {
        return false;
    }
    return ParseJsonPsram(data, len, [&out](const cJSON* root) { return ParseArticleRoot(root, out); });
}

// ------------------------------ shared helpers ------------------------------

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
    return std::fread(out.data(), 1, static_cast<size_t>(size), file.get()) == static_cast<size_t>(size);
}

static std::string IndexUrl() {
    return std::string(cloudzao_news_base_url) + "/edition/today/index.json";
}

static std::string ArticleUrl(const char* id) {
    return std::string(cloudzao_news_base_url) + "/article/" + id + ".json";
}

// ------------------------------ index service ------------------------------

static void PublishIndex(NewsIndexPtr next) {
    {
        std::lock_guard<std::mutex> lock(s_index_mu);
        s_index = std::move(next);
    }
    s_index_revision.fetch_add(1, std::memory_order_release);
}

NewsIndexPtr NewsIndexSnapshot() {
    std::lock_guard<std::mutex> lock(s_index_mu);
    return s_index;
}

uint32_t NewsIndexRevision() {
    return s_index_revision.load(std::memory_order_acquire);
}

bool NewsIsBusy() {
    return s_refresh_busy.load(std::memory_order_acquire);
}

size_t NewsBuildView(const NewsIndex& index, int category_index, uint16_t* out, size_t capacity) {
    if (out == nullptr || capacity == 0) {
        return 0;
    }
    const char* name = nullptr;
    if (category_index >= 0 && category_index < static_cast<int>(index.category_count)) {
        name = index.categories[category_index].name;
    }
    size_t count = 0;
    const uint16_t limit =
        index.count < kNewsMaxIndexItems ? index.count : static_cast<uint16_t>(kNewsMaxIndexItems);
    for (uint16_t i = 0; i < limit && count < capacity; ++i) {
        if (name == nullptr || std::strcmp(index.items[i].category, name) == 0) {
            out[count++] = i;
        }
    }
    return count;
}

void NewsLoadCache() {
    {
        std::lock_guard<std::mutex> lock(s_index_mu);
        if (s_index != nullptr || s_cache_attempted) {
            return;
        }
        s_cache_attempted = true;
    }
    std::string body;
    if (!ReadFileBytes(SD_PATH_NEWS "/index-today.json", kMaxIndexBytes, body)) {
        return;
    }
    auto index = MakeIndex();
    if (index == nullptr) {
        return;
    }
    NewsIndex* raw = const_cast<NewsIndex*>(index.get());
    if (!ParseJsonPsram(body.data(), body.size(), [raw](const cJSON* root) { return ParseIndexRoot(root, *raw); })) {
        return;
    }
    PublishIndex(std::move(index));
}

static void RunRefresh(const std::shared_ptr<NewsRequestState>& state) {
    auto finish = [&](bool ok, const char* error) {
        if (!ok && error != nullptr) {
            SetError(state->error, sizeof(state->error), error);
        }
        state->ok = ok;
        state->completed.store(true, std::memory_order_release);
        s_refresh_busy.store(false, std::memory_order_release);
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
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        finish(false, LangString_TASK_CONN_FAIL);
        return;
    }
    http->SetTimeout(kHttpTimeoutMs);
    ApiApplyCommonHeaders(http);
    const std::string url = IndexUrl();
    if (!http->Open("GET", url.c_str())) {
        finish(false, LangString_TASK_REQUEST_FAIL);
        return;
    }
    const int status = http->GetStatusCode();
    std::string body = http->ReadAll();
    http->Close();
    if (status == 503) {
        finish(false, "今日内容尚未生成");
        return;
    }
    if (status != 200) {
        finish(false, LangString_TASK_REQUEST_FAIL);
        return;
    }
    if (body.empty() || body.size() > kMaxIndexBytes) {
        finish(false, LangString_TASK_REQUEST_FAIL);
        return;
    }
    auto index = MakeIndex();
    if (index == nullptr) {
        finish(false, LangString_TASK_PARSE_FAIL);
        return;
    }
    NewsIndex* raw = const_cast<NewsIndex*>(index.get());
    if (!ParseJsonPsram(body.data(), body.size(), [raw](const cJSON* root) { return ParseIndexRoot(root, *raw); })) {
        finish(false, LangString_TASK_PARSE_FAIL);
        return;
    }
    PublishIndex(std::move(index));
    {
        SdAccessTransaction access;
        if (access && SdEnsureDirectory(SD_PATH_NEWS) == 1) {
            WriteFileAtomic(SD_PATH_NEWS "/index-today.json", reinterpret_cast<const uint8_t*>(body.data()),
                            body.size());
        }
    }
    finish(true, nullptr);
}

NewsRequest NewsRefreshAsync() {
    if (s_refresh_busy.exchange(true, std::memory_order_acq_rel)) {
        return {};
    }
    try {
        auto state = std::make_shared<NewsRequestState>();
        if (TaskExecutor::Schedule([state] { RunRefresh(state); }, TaskDomain::NetworkIo)) {
            return state;
        }
    } catch (const std::bad_alloc&) {
    }
    s_refresh_busy.store(false, std::memory_order_release);
    return {};
}

// ------------------------------ article service ------------------------------

static bool LoadArticle(const char* id, NewsItem& out, char* error, size_t error_size) {
    char path[96] = {};
    std::snprintf(path, sizeof(path), SD_PATH_NEWS_ARTICLES "/%s.json", id);
    std::string cached;
    if (ReadFileBytes(path, kMaxArticleBytes, cached) && ParseArticleBytes(cached.data(), cached.size(), out)) {
        return true;
    }

    PowerNeedHold hold(PowerNeed::OtaDownload);
    if (!Board::GetInstance().EnsureNetworkReady()) {
        SetError(error, error_size, LangString_TASK_NET_NOT_READY);
        return false;
    }
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        SetError(error, error_size, LangString_TASK_NO_NETWORK);
        return false;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        SetError(error, error_size, LangString_TASK_CONN_FAIL);
        return false;
    }
    http->SetTimeout(kHttpTimeoutMs);
    ApiApplyCommonHeaders(http);
    const std::string url = ArticleUrl(id);
    if (!http->Open("GET", url.c_str())) {
        SetError(error, error_size, LangString_TASK_REQUEST_FAIL);
        return false;
    }
    const int status = http->GetStatusCode();
    std::string body = http->ReadAll();
    http->Close();
    if (status == 404) {
        SetError(error, error_size, "文章不存在或已过期");
        return false;
    }
    if (status != 200 || body.empty() || body.size() > kMaxArticleBytes) {
        SetError(error, error_size, LangString_TASK_REQUEST_FAIL);
        return false;
    }
    if (!ParseArticleBytes(body.data(), body.size(), out)) {
        SetError(error, error_size, LangString_TASK_PARSE_FAIL);
        return false;
    }
    {
        SdAccessTransaction access;
        if (access && SdEnsureDirectory(SD_PATH_NEWS_ARTICLES) == 1) {
            WriteFileAtomic(path, reinterpret_cast<const uint8_t*>(body.data()), body.size());
        }
    }
    return true;
}

static void ArticleWorker() {
    for (;;) {
        std::string id;
        NewsArticlePtr state;
        {
            std::lock_guard<std::mutex> lock(s_article_mu);
            if (s_article_pending.empty()) {
                s_article_worker.store(false, std::memory_order_release);
                return;
            }
            id = std::move(s_article_pending);
            s_article_pending.clear();
            state = s_article_current;
        }
        if (state == nullptr || id != state->id) {
            continue;
        }
        NewsItem item;
        char error[80] = {};
        const bool ok = LoadArticle(id.c_str(), item, error, sizeof(error));
        state->ok = ok;
        if (ok) {
            state->item = std::move(item);
        } else {
            SetError(state->error, sizeof(state->error), error);
        }
        state->completed.store(true, std::memory_order_release);
    }
}

NewsArticlePtr NewsArticleRequest(const char* id) {
    if (id == nullptr || id[0] == '\0' || std::strlen(id) >= 20) {
        return nullptr;
    }
    auto state = std::make_shared<NewsArticleState>();
    CopyText(state->id, sizeof(state->id), id);
    {
        std::lock_guard<std::mutex> lock(s_article_mu);
        s_article_current = state;
        s_article_pending = id;
    }
    if (!s_article_worker.exchange(true, std::memory_order_acq_rel)) {
        if (!TaskExecutor::Schedule([] { ArticleWorker(); }, TaskDomain::NetworkIo)) {
            s_article_worker.store(false, std::memory_order_release);
            return nullptr;
        }
    }
    return state;
}

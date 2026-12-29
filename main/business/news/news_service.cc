#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>
#include <cJSON.h>
#include "news_service.h"
#include "assets/lang_config.h"
#include "boards/common/board/board.h"
#include "infra/network/endpoints/cloudzao_endpoints.h"
#include "infra/network/http/api_http.h"
#include "infra/storage/file_write.h"
#include "infra/storage/json_file.h"
#include "infra/storage/sd_paths.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "News";
static constexpr size_t kMaxFeedBytes = 256 * 1024;
static constexpr size_t kMaxItems = 30;
static constexpr size_t kMaxBlocks = 40;
static constexpr size_t kMaxImagesPerItem = 3;
static constexpr int kHttpTimeoutMs = 12000;

static std::mutex s_mu;
static NewsFeedPtr s_feed;
static std::atomic<uint32_t> s_revision{0};
static std::atomic<bool> s_busy{false};
static bool s_cache_attempted = false;
static bool s_cached_loaded = false;

static std::string TruncUtf8(const char* text, size_t max_bytes) {
    if (text == nullptr) {
        return {};
    }
    size_t len = std::strlen(text);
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
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(parent, key);
    if (cJSON_IsString(item) && item->valuestring != nullptr) {
        return TruncUtf8(item->valuestring, max_bytes);
    }
    return fallback;
}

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
        out.type = type == "p" ? NewsBlockType::Paragraph : (type == "h" ? NewsBlockType::Heading : NewsBlockType::Quote);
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
        const cJSON* url = cJSON_GetObjectItemCaseSensitive(node, "url");
        if (!cJSON_IsString(url) || url->valuestring == nullptr || url->valuestring[0] == '\0') {
            return false;
        }
        out.type = NewsBlockType::Image;
        out.image.url = TruncUtf8(url->valuestring, 512);
        out.caption = TextOf(node, "caption", 160);
        ++image_count;
        return true;
    }
    return false;
}

static bool ParseFeedRoot(const cJSON* root, NewsFeed& out) {
    out = {};
    if (!cJSON_IsObject(root)) {
        return false;
    }
    out.date = TextOf(root, "date", 16);
    out.updated_at = TextOf(root, "updated_at", 40);
    const cJSON* items = cJSON_GetObjectItemCaseSensitive(root, "items");
    if (!cJSON_IsArray(items)) {
        return false;
    }
    const cJSON* node = nullptr;
    cJSON_ArrayForEach(node, items) {
        if (out.items.size() >= kMaxItems) {
            break;
        }
        if (!cJSON_IsObject(node)) {
            continue;
        }
        NewsItem item;
        item.id = TextOf(node, "id", 32);
        item.title = TextOf(node, "title", 160);
        if (item.id.empty() || item.title.empty()) {
            continue;
        }
        item.source = TextOf(node, "source", 60, "网络");
        item.category = TextOf(node, "category", 30, "要闻");
        item.published_at = TextOf(node, "published_at", 40);
        item.url = TextOf(node, "url", 512);
        item.digest = TextOf(node, "digest", 400);
        const cJSON* cover = cJSON_GetObjectItemCaseSensitive(node, "cover");
        ParseImage(cover, item.cover);
        const cJSON* blocks = cJSON_GetObjectItemCaseSensitive(node, "blocks");
        if (cJSON_IsArray(blocks)) {
            const cJSON* block = nullptr;
            size_t image_count = 0;
            cJSON_ArrayForEach(block, blocks) {
                if (item.blocks.size() >= kMaxBlocks) {
                    break;
                }
                NewsBlock parsed;
                if (ParseBlock(block, parsed, image_count)) {
                    item.blocks.push_back(std::move(parsed));
                }
            }
        }
        out.items.push_back(std::move(item));
    }
    return !out.items.empty();
}

static bool ParseFeedBytes(const char* data, size_t len, NewsFeed& out) {
    if (data == nullptr || len == 0 || len > kMaxFeedBytes) {
        return false;
    }
    // body 以 std::string 持有，末尾隐含 '\0'；cJSON 的长度需包含终止符，否则 require_null_terminated 校验失败。
    JsonFileRoot root(cJSON_ParseWithLengthOpts(data, len + 1, nullptr, true), cJSON_Delete);
    return ParseFeedRoot(root.get(), out);
}

static void Publish(NewsFeed&& feed) {
    auto next = std::make_shared<NewsFeed>(std::move(feed));
    {
        std::lock_guard<std::mutex> lock(s_mu);
        s_feed = next;
    }
    s_revision.fetch_add(1, std::memory_order_release);
}

NewsFeedPtr NewsSnapshot() {
    std::lock_guard<std::mutex> lock(s_mu);
    return s_feed;
}

uint32_t NewsSnapshotRevision() {
    return s_revision.load(std::memory_order_acquire);
}

bool NewsIsBusy() {
    return s_busy.load(std::memory_order_acquire);
}

void NewsLoadCache() {
    {
        std::lock_guard<std::mutex> lock(s_mu);
        if (s_feed != nullptr || s_cache_attempted) {
            return;
        }
        s_cache_attempted = true;
    }
    JsonFileRoot root(nullptr, cJSON_Delete);
    if (!ReadJsonFile(TAG, SD_PATH_NEWS "/today.json", kMaxFeedBytes, root)) {
        return;
    }
    if (root == nullptr) {
        return;
    }
    NewsFeed feed;
    if (!ParseFeedRoot(root.get(), feed)) {
        return;
    }
    Publish(std::move(feed));
    std::lock_guard<std::mutex> lock(s_mu);
    s_cached_loaded = true;
}

static void RunRefresh(const std::shared_ptr<NewsRefreshState>& state) {
    auto finish = [&](bool ok, const char* error) {
        if (!ok && error != nullptr) {
            std::strncpy(state->error, error, sizeof(state->error) - 1);
            state->error[sizeof(state->error) - 1] = '\0';
        }
        state->ok = ok;
        state->completed.store(true, std::memory_order_release);
        s_busy.store(false, std::memory_order_release);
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
    if (!http->Open("GET", cloudzao_news_today_url)) {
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
    if (body.empty() || body.size() > kMaxFeedBytes) {
        finish(false, LangString_TASK_REQUEST_FAIL);
        return;
    }
    NewsFeed feed;
    if (!ParseFeedBytes(body.data(), body.size(), feed)) {
        finish(false, LangString_TASK_PARSE_FAIL);
        return;
    }
    try {
        Publish(std::move(feed));
    } catch (const std::bad_alloc&) {
        finish(false, LangString_TASK_PARSE_FAIL);
        return;
    }
    {
        SdAccessTransaction access;
        if (access && SdEnsureDirectory(SD_PATH_NEWS) == 1) {
            WriteFileAtomic(SD_PATH_NEWS "/today.json", reinterpret_cast<const uint8_t*>(body.data()), body.size());
        }
    }
    finish(true, nullptr);
}

NewsRequest NewsRefreshAsync() {
    if (s_busy.exchange(true, std::memory_order_acq_rel)) {
        return {};
    }
    try {
        auto state = std::make_shared<NewsRefreshState>();
        if (TaskExecutor::Schedule([state] { RunRefresh(state); }, TaskDomain::NetworkIo)) {
            return state;
        }
    } catch (const std::bad_alloc&) {
    }
    s_busy.store(false, std::memory_order_release);
    return {};
}

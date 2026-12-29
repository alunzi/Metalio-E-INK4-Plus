#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <esp_heap_caps.h>
#include "news_image.h"
#include "boards/common/board/board.h"
#include "boards/common/storage/sd_access.h"
#include "infra/image/image_decode.h"
#include "infra/network/http/api_http.h"
#include "infra/storage/file_write.h"
#include "infra/storage/sd_paths.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr int kSlots = 8;
static constexpr int kHttpTimeoutMs = 10000;
static constexpr size_t kMaxDownloadBytes = 220 * 1024;
static constexpr size_t kCacheMaxBytes = 24 * 1024 * 1024;  // SD 图片缓存总上限
static constexpr size_t kCacheKeepBytes = 20 * 1024 * 1024;  // 超限后按 mtime 淘汰到此尺寸
static constexpr size_t kCacheHeaderBytes = 8;

struct ImageSlot {
    lv_obj_t* widget = nullptr;
    uint32_t gen = 0;
    bool loading = false;
    int max_w = 0;
    int max_h = 0;
    std::string url;
    uint8_t* shown = nullptr;  // PSRAM，L8 像素
    lv_image_dsc_t dsc{};
};

struct ImageRequest {
    uint32_t gen = 0;
    uint32_t epoch = 0;
    std::string url;
    int max_w = 0;
    int max_h = 0;
};

struct PendingImage {
    uint32_t gen = 0;
    uint32_t epoch = 0;
    uint8_t* data = nullptr;  // PSRAM，L8 像素
    uint16_t w = 0;
    uint16_t h = 0;
};

struct CacheEntry {
    time_t mtime = 0;
    size_t size = 0;
    char name[64] = {};
};

static ImageSlot s_slots[kSlots];
static uint32_t s_next_gen = 1;
static std::atomic<uint32_t> s_epoch{1};
static std::mutex s_mu;
static std::vector<PendingImage> s_pending;
static std::deque<ImageRequest> s_queue;
static std::atomic<bool> s_worker_running{false};
static std::atomic<uint32_t> s_cache_writes{0};

// ------------------------------ SD cache (NWL8) ------------------------------

static uint64_t HashKey(const char* url, int max_w, int max_h) {
    uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(url); *p; ++p) {
        hash ^= *p;
        hash *= 1099511628211ULL;
    }
    hash ^= static_cast<uint64_t>(static_cast<uint32_t>(max_w));
    hash *= 1099511628211ULL;
    hash ^= static_cast<uint64_t>(static_cast<uint32_t>(max_h));
    hash *= 1099511628211ULL;
    return hash;
}

static void CachePath(uint64_t key, char* out, size_t size) {
    std::snprintf(out, size, SD_PATH_NEWS_IMAGES "/%016llx.nwl8", static_cast<unsigned long long>(key));
}

static bool ReadCache(uint64_t key, uint8_t*& pixels, uint16_t& out_w, uint16_t& out_h) {
    char path[96];
    CachePath(key, path, sizeof(path));
    SdAccessTransaction access;
    if (!access) {
        return false;
    }
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(path, "rb"), std::fclose);
    if (!file) {
        return false;
    }
    uint8_t header[kCacheHeaderBytes] = {};
    if (std::fread(header, 1, sizeof(header), file.get()) != sizeof(header) ||
        std::memcmp(header, "NWL8", 4) != 0) {
        return false;
    }
    const uint16_t w = static_cast<uint16_t>(header[4] | (header[5] << 8));
    const uint16_t h = static_cast<uint16_t>(header[6] | (header[7] << 8));
    if (w == 0 || h == 0 || w > 1024 || h > 1024) {
        return false;
    }
    const size_t bytes = static_cast<size_t>(w) * h;
    auto* data = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (data == nullptr) {
        return false;
    }
    if (std::fread(data, 1, bytes, file.get()) != bytes) {
        heap_caps_free(data);
        return false;
    }
    pixels = data;
    out_w = w;
    out_h = h;
    return true;
}

static void TrimCache() {
    if ((s_cache_writes.fetch_add(1, std::memory_order_relaxed) % 8u) != 0) {
        return;
    }
    SdAccessTransaction access;
    if (!access) {
        return;
    }
    DIR* dir = opendir(SD_PATH_NEWS_IMAGES);
    if (dir == nullptr) {
        return;
    }
    std::vector<CacheEntry> entries;
    entries.reserve(160);
    size_t total_bytes = 0;
    struct dirent* item = nullptr;
    while ((item = readdir(dir)) != nullptr) {
        if (item->d_name[0] == '.') {
            continue;
        }
        const size_t name_len = std::strlen(item->d_name);
        if (name_len < 6 || name_len >= sizeof(CacheEntry::name) ||
            std::strcmp(item->d_name + name_len - 5, ".nwl8") != 0) {
            continue;
        }
        char path[96];
        std::snprintf(path, sizeof(path), SD_PATH_NEWS_IMAGES "/%s", item->d_name);
        struct stat st = {};
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        CacheEntry entry;
        entry.mtime = st.st_mtime;
        entry.size = static_cast<size_t>(st.st_size);
        std::memcpy(entry.name, item->d_name, name_len + 1);
        total_bytes += entry.size;
        entries.push_back(entry);
        if (entries.size() > 4000) {
            break;
        }
    }
    closedir(dir);
    if (total_bytes <= kCacheMaxBytes) {
        return;
    }
    std::sort(entries.begin(), entries.end(),
              [](const CacheEntry& a, const CacheEntry& b) { return a.mtime < b.mtime; });
    for (const auto& entry : entries) {
        if (total_bytes <= kCacheKeepBytes) {
            break;
        }
        char path[96];
        std::snprintf(path, sizeof(path), SD_PATH_NEWS_IMAGES "/%s", entry.name);
        if (unlink(path) == 0) {
            total_bytes -= entry.size;
        }
    }
}

static void WriteCache(uint64_t key, const uint8_t* pixels, uint16_t w, uint16_t h) {
    const size_t bytes = static_cast<size_t>(w) * h;
    auto* buffer = static_cast<uint8_t*>(heap_caps_malloc(kCacheHeaderBytes + bytes,
                                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (buffer == nullptr) {
        return;
    }
    std::memcpy(buffer, "NWL8", 4);
    buffer[4] = static_cast<uint8_t>(w & 0xFF);
    buffer[5] = static_cast<uint8_t>((w >> 8) & 0xFF);
    buffer[6] = static_cast<uint8_t>(h & 0xFF);
    buffer[7] = static_cast<uint8_t>((h >> 8) & 0xFF);
    std::memcpy(buffer + kCacheHeaderBytes, pixels, bytes);

    char path[96];
    CachePath(key, path, sizeof(path));
    bool written = false;
    {
        SdAccessTransaction access;
        if (access && SdEnsureDirectory(SD_PATH_NEWS_IMAGES) == 1) {
            written = WriteFileAtomic(path, buffer, kCacheHeaderBytes + bytes);
        }
    }
    heap_caps_free(buffer);
    if (written) {
        TrimCache();
    }
}

// ------------------------------ download + decode ------------------------------

static bool DownloadImage(const std::string& url, std::string& out) {
    if (!Board::GetInstance().EnsureNetworkReady()) {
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
    http->SetTimeout(kHttpTimeoutMs);
    ApiApplyCommonHeaders(http);
    if (!http->Open("GET", url.c_str())) {
        return false;
    }
    const int status = http->GetStatusCode();
    if (status == 200) {
        out = http->ReadAll();
    }
    http->Close();
    return status == 200 && !out.empty() && out.size() <= kMaxDownloadBytes;
}

static bool LoadImage(const ImageRequest& req, uint8_t*& pixels, uint16_t& out_w, uint16_t& out_h) {
    const uint64_t key = HashKey(req.url.c_str(), req.max_w, req.max_h);
    if (ReadCache(key, pixels, out_w, out_h)) {
        return true;
    }
    std::string data;
    if (!DownloadImage(req.url, data)) {
        return false;
    }
    RasterImage raster;
    if (!DecodeImageToL8(reinterpret_cast<const uint8_t*>(data.data()), data.size(), req.max_w, req.max_h, raster) ||
        raster.empty()) {
        return false;
    }
    const size_t bytes = static_cast<size_t>(raster.width) * raster.height;
    auto* out = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (out == nullptr) {
        return false;
    }
    std::memcpy(out, raster.pixels.data(), bytes);
    pixels = out;
    out_w = raster.width;
    out_h = raster.height;
    WriteCache(key, out, out_w, out_h);
    return true;
}

// 单 worker 串行处理队列：任一时刻只解码一张图，避免内部 RAM 与解码器并发峰值。
static void ImageWorker() {
    for (;;) {
        ImageRequest req;
        {
            std::lock_guard<std::mutex> lock(s_mu);
            if (s_queue.empty()) {
                s_worker_running.store(false, std::memory_order_release);
                return;
            }
            req = std::move(s_queue.front());
            s_queue.pop_front();
        }
        if (req.epoch != s_epoch.load(std::memory_order_acquire)) {
            continue;
        }
        uint8_t* pixels = nullptr;
        uint16_t w = 0;
        uint16_t h = 0;
        bool ok = false;
        {
            PowerNeedHold hold(PowerNeed::OtaDownload);
            ok = LoadImage(req, pixels, w, h);
        }
        std::lock_guard<std::mutex> lock(s_mu);
        if (req.epoch != s_epoch.load(std::memory_order_acquire)) {
            if (pixels != nullptr) {
                heap_caps_free(pixels);
            }
            continue;
        }
        if (!ok) {
            for (auto& slot : s_slots) {
                if (slot.gen == req.gen) {
                    slot.loading = false;
                }
            }
            continue;
        }
        s_pending.push_back(PendingImage{req.gen, req.epoch, pixels, w, h});
    }
}

// ------------------------------ public API ------------------------------

static void ReleaseSlot(ImageSlot& slot) {
    slot.widget = nullptr;
    slot.gen = 0;
    slot.loading = false;
    slot.max_w = 0;
    slot.max_h = 0;
    slot.url.clear();
    if (slot.shown != nullptr) {
        heap_caps_free(slot.shown);
        slot.shown = nullptr;
    }
    std::memset(&slot.dsc, 0, sizeof(slot.dsc));
}

void NewsImageLoadAsync(lv_obj_t* image, const char* url, int max_w, int max_h) {
    if (image == nullptr || url == nullptr || url[0] == '\0' || max_w <= 0 || max_h <= 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(s_mu);
    ImageSlot* target = nullptr;
    for (auto& slot : s_slots) {
        if (slot.widget == image) {
            target = &slot;
            break;
        }
    }
    if (target != nullptr) {
        // 同一控件重复请求同一图片：已显示或正在加载则保持现状（滚动抖动时不重复解码）。
        if (target->url == url && target->max_w == max_w && target->max_h == max_h &&
            (target->shown != nullptr || target->loading)) {
            return;
        }
        ReleaseSlot(*target);
    } else {
        for (auto& slot : s_slots) {
            if (slot.widget == nullptr) {
                target = &slot;
                break;
            }
        }
    }
    if (target == nullptr) {
        return;
    }
    target->widget = image;
    target->gen = s_next_gen++;
    target->loading = true;
    target->max_w = max_w;
    target->max_h = max_h;
    target->url = url;
    s_queue.push_back(ImageRequest{target->gen, s_epoch.load(std::memory_order_acquire), std::string(url), max_w,
                                   max_h});
    if (!s_worker_running.exchange(true, std::memory_order_acq_rel)) {
        if (!TaskExecutor::Schedule([] { ImageWorker(); }, TaskDomain::NetworkIo)) {
            s_worker_running.store(false, std::memory_order_release);
            s_queue.clear();
            for (auto& slot : s_slots) {
                if (slot.loading) {
                    slot.loading = false;
                }
            }
        }
    }
}

void NewsImagePoll() {
    std::vector<PendingImage> ready;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        ready.swap(s_pending);
    }
    if (ready.empty()) {
        return;
    }
    const uint32_t epoch = s_epoch.load(std::memory_order_acquire);
    for (auto& pending : ready) {
        ImageSlot* target = nullptr;
        {
            std::lock_guard<std::mutex> lock(s_mu);
            if (pending.epoch != epoch) {
                heap_caps_free(pending.data);
                continue;
            }
            for (auto& slot : s_slots) {
                if (slot.gen == pending.gen && slot.widget != nullptr) {
                    target = &slot;
                    break;
                }
            }
            if (target != nullptr) {
                if (target->shown != nullptr) {
                    heap_caps_free(target->shown);
                }
                target->shown = pending.data;
                target->loading = false;
                std::memset(&target->dsc, 0, sizeof(target->dsc));
                target->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
                target->dsc.header.cf = LV_COLOR_FORMAT_L8;
                target->dsc.header.flags = 0;
                target->dsc.header.w = pending.w;
                target->dsc.header.h = pending.h;
                target->dsc.header.stride = pending.w;
                target->dsc.data_size = static_cast<uint32_t>(pending.w) * pending.h;
                target->dsc.data = pending.data;
            } else {
                heap_caps_free(pending.data);
            }
        }
        if (target != nullptr && lv_obj_is_valid(target->widget)) {
            lv_image_set_src(target->widget, &target->dsc);
            lv_obj_invalidate(target->widget);
        }
    }
}

void NewsImageRelease(lv_obj_t* image) {
    if (image == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(s_mu);
    for (auto& slot : s_slots) {
        if (slot.widget == image) {
            ReleaseSlot(slot);
            return;
        }
    }
}

void NewsImageCancelAll() {
    std::lock_guard<std::mutex> lock(s_mu);
    s_epoch.fetch_add(1, std::memory_order_acq_rel);
    for (auto& slot : s_slots) {
        ReleaseSlot(slot);
    }
    s_queue.clear();
    for (auto& pending : s_pending) {
        heap_caps_free(pending.data);
    }
    s_pending.clear();
}

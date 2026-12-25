#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include "list_thumbnail_cache.h"
#include "infra/diagnostics/firmware_memory.h"
#include "infra/storage/file_write.h"
#include "infra/storage/sd_paths.h"
#include "boards/common/storage/sd_access.h"

static constexpr const char* TAG = "ListThumbCache";

struct CachedListThumbnail {
    std::string path;           // 文件标识，仅用于缓存匹配，不输出日志
    int width = 0, height = 0;  // 请求的解码边界
    ThumbnailFit fit;           // 同尺寸的完整图和裁切图不能混用
    size_t bytes = 0;           // 文件版本：长度
    int64_t mtime = 0;          // 文件版本：修改时间
    uint64_t used = 0;          // 最近使用次序
    RasterImage image;          // 缓存持有像素，控件使用独立副本
};

static std::mutex s_mutex;
static std::vector<CachedListThumbnail> s_cache;
static uint64_t s_used = 0;
static std::atomic<bool> s_reclaim_pending{false};
static unsigned s_mount_generation = 0;  // 缓存所属介质代次

static void CheckMediumLocked() {
    const unsigned generation = SdAccessMountGeneration();
    const bool reclaim = s_reclaim_pending.exchange(false);
    if (generation != s_mount_generation || reclaim) {
        std::vector<CachedListThumbnail>().swap(s_cache);
        s_mount_generation = generation;
    }
}

static constexpr size_t kCapacity = 4 * 1024 * 1024;  // 书架封面与壁纸缩略图共享的像素缓存上限
static constexpr size_t kMaxEntries = 96;             // 同时最多保留的缩略图数量
static constexpr char kDiskMagic[4] = {'M', 'T', 'H', '1'};
static constexpr size_t kDiskHeaderBytes = 24;        // 固定头部，后接 width*height 个 L8 像素

static size_t TrimListThumbnails() {
    size_t used = 0;
    for (const auto& item : s_cache) {
        used += item.image.pixels.capacity();
    }
    const size_t budget = std::min(kCapacity, FirmwarePsramCacheBudget(used));
    while (!s_cache.empty() && used > budget) {
        const auto oldest = std::min_element(s_cache.begin(), s_cache.end(),
                                             [](const auto& a, const auto& b) { return a.used < b.used; });
        used -= oldest->image.pixels.capacity();
        s_cache.erase(oldest);
    }
    return budget;
}

static void ReclaimListThumbnails(void*) {
    s_reclaim_pending.store(true);
    std::unique_lock<std::mutex> lock(s_mutex, std::try_to_lock);
    if (lock.owns_lock()) {
        s_reclaim_pending.store(false);
        std::vector<CachedListThumbnail>().swap(s_cache);
    }
}

// 磁盘缓存按文件进入缓存时的维度、裁切方式和源文件版本定位，源文件变化后自然失配。
static uint64_t ThumbDiskKey(const char* path, int width, int height, ThumbnailFit fit, size_t bytes, int64_t mtime) {
    uint64_t hash = 14695981039346656037ULL;
    const auto mix = [&hash](const void* data, size_t size) {
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            hash ^= p[i];
            hash *= 1099511628211ULL;
        }
    };
    mix(path, std::strlen(path) + 1);
    mix(&width, sizeof(width));
    mix(&height, sizeof(height));
    const uint8_t kind = static_cast<uint8_t>(fit);
    mix(&kind, 1);
    mix(&bytes, sizeof(bytes));
    mix(&mtime, sizeof(mtime));
    return hash;
}

static bool ThumbDiskPath(const char* path, int width, int height, ThumbnailFit fit, size_t bytes, int64_t mtime,
                          uint64_t& key, std::string& out) {
    if (path == nullptr || path[0] == '\0' || width <= 0 || height <= 0) {
        return false;
    }
    constexpr size_t kMountPrefix = sizeof(SD_MOUNT_POINT);
    if (std::strncmp(path, SD_MOUNT_POINT "/", kMountPrefix) != 0) {
        return false;
    }
    key = ThumbDiskKey(path, width, height, fit, bytes, mtime);
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx.l8", static_cast<unsigned long long>(key));
    out = std::string(SD_PATH_THUMB_CACHE) + "/" + name;
    return true;
}

static bool LoadListThumbnailDisk(const std::string& path, int width, int height, ThumbnailFit fit, uint64_t key,
                                  RasterImage& out) try {
    const size_t max_size = size_t(width) * size_t(height);
    // 读盘同样受介质事务保护，待机/卸卡期间不打开新文件。
    SdAccessTransaction transaction;
    if (max_size == 0 || !transaction || !FirmwarePsramCanAllocate(max_size)) {
        return false;
    }
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(path.c_str(), "rb"), std::fclose);
    if (!file) {
        return false;
    }
    uint8_t header[kDiskHeaderBytes];
    if (std::fread(header, 1, sizeof(header), file.get()) != sizeof(header) ||
        std::memcmp(header, kDiskMagic, sizeof(kDiskMagic)) != 0) {
        return false;
    }
    const int stored_w = header[4] | (int(header[5]) << 8);
    const int stored_h = header[6] | (int(header[7]) << 8);
    uint64_t stored_key = 0;
    for (int i = 0; i < 8; ++i) {
        stored_key |= uint64_t(header[10 + i]) << (8 * i);
    }
    // 实际像素尺寸可小于请求边界（按比例适配），但不得超出请求范围或文件版本。
    if (stored_w <= 0 || stored_h <= 0 || stored_w > width || stored_h > height ||
        header[8] != static_cast<uint8_t>(fit) || stored_key != key) {
        return false;
    }
    const size_t size = size_t(stored_w) * size_t(stored_h);
    out.pixels.resize(size);
    if (std::fread(out.pixels.data(), 1, size, file.get()) != size) {
        out.Reset();
        return false;
    }
    out.width = static_cast<uint16_t>(stored_w);
    out.height = static_cast<uint16_t>(stored_h);
    out.BindDsc();
    ESP_LOGI(TAG, "thumb disk hit %dx%d (requested %dx%d)", stored_w, stored_h, width, height);
    return true;
} catch (const std::bad_alloc&) {
    out.Reset();
    return false;
}

static void SaveListThumbnailDisk(const char* src_path, int width, int height, ThumbnailFit fit, size_t bytes,
                                  int64_t mtime, const RasterImage& image) try {
    if (image.empty() || bytes == 0 || SdAccessIsQuiescing()) {
        return;
    }
    uint64_t key = 0;
    std::string path;
    if (!ThumbDiskPath(src_path, width, height, fit, bytes, mtime, key, path)) {
        return;
    }
    // 头部记录实际图像尺寸，与内存缓存中图像一致；请求尺寸只参与缓存键。
    const int stored_w = image.width;
    const int stored_h = image.height;
    const size_t size = image.pixels.size();
    if (stored_w <= 0 || stored_h <= 0 || size != size_t(stored_w) * size_t(stored_h)) {
        return;
    }
    std::vector<uint8_t> body(kDiskHeaderBytes + size);
    std::memcpy(body.data(), kDiskMagic, sizeof(kDiskMagic));
    body[4] = static_cast<uint8_t>(stored_w & 0xFF);
    body[5] = static_cast<uint8_t>((stored_w >> 8) & 0xFF);
    body[6] = static_cast<uint8_t>(stored_h & 0xFF);
    body[7] = static_cast<uint8_t>((stored_h >> 8) & 0xFF);
    body[8] = static_cast<uint8_t>(fit);
    body[9] = 0;
    for (int i = 0; i < 8; ++i) {
        body[10 + i] = static_cast<uint8_t>((key >> (8 * i)) & 0xFF);
    }
    std::memcpy(body.data() + kDiskHeaderBytes, image.pixels.data(), size);
    if (!SdEnsureDirectory(SD_PATH_THUMB_CACHE)) {
        ESP_LOGW(TAG, "thumb disk dir unavailable errno=%d", errno);
        return;
    }
    if (!WriteFileAtomic(path.c_str(), body.data(), body.size())) {
        ESP_LOGW(TAG, "thumb disk write failed");
        return;
    }
    ESP_LOGI(TAG, "thumb disk saved %dx%d bytes=%u", stored_w, stored_h, static_cast<unsigned>(size));
} catch (const std::bad_alloc&) {
    ESP_LOGD(TAG, "thumbnail disk buffer unavailable");
}

// 调用方须持有 s_mutex；复用容量与条数上限，超出时淘汰最久未使用项。
static bool StoreLocked(const char* path, int width, int height, ThumbnailFit fit, size_t bytes, int64_t mtime,
                        const RasterImage& image) {
    size_t used = 0;
    for (auto it = s_cache.begin(); it != s_cache.end();) {
        if (it->path == path && it->width == width && it->height == height && it->fit == fit) {
            it = s_cache.erase(it);
        } else {
            used += it->image.pixels.capacity();
            ++it;
        }
    }
    const size_t budget = std::min(kCapacity, FirmwarePsramCacheBudget(used));
    if (image.pixels.size() > budget) {
        return false;
    }
    while (!s_cache.empty() && (used + image.pixels.size() > budget || s_cache.size() >= kMaxEntries)) {
        const auto oldest = std::min_element(s_cache.begin(), s_cache.end(),
                                             [](const auto& a, const auto& b) { return a.used < b.used; });
        used -= oldest->image.pixels.capacity();
        s_cache.erase(oldest);
    }
    s_cache.push_back({path, width, height, fit, bytes, mtime, ++s_used, image});
    return true;
}

bool PeekListThumbnail(const char* path, int width, int height, size_t bytes, int64_t mtime, RasterImage& out,
                       ThumbnailFit fit) try {
    if (!path || width <= 0 || height <= 0) {
        return false;
    }
    FirmwareMemoryDemand demand(size_t(width) * size_t(height));
    std::lock_guard<std::mutex> lock(s_mutex);
    CheckMediumLocked();
    TrimListThumbnails();
    for (auto& item : s_cache) {
        if (item.path != path || item.width != width || item.height != height || item.fit != fit ||
            item.bytes != bytes || item.mtime != mtime) {
            continue;
        }
        if (!FirmwarePsramCanAllocate(item.image.pixels.size())) {
            return false;
        }
        out = item.image;
        item.used = ++s_used;
        return true;
    }
    return false;
} catch (const std::bad_alloc&) {
    return false;
}

bool GetListThumbnail(const char* path, int width, int height, size_t bytes, int64_t mtime, RasterImage& out,
                      ThumbnailFit fit) try {
    if (!path || width <= 0 || height <= 0) {
        return false;
    }
    FirmwareMemoryDemand demand(size_t(width) * size_t(height));
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        CheckMediumLocked();
        TrimListThumbnails();
        for (auto& item : s_cache) {
            if (item.path != path || item.width != width || item.height != height || item.fit != fit ||
                item.bytes != bytes || item.mtime != mtime) {
                continue;
            }
            if (!FirmwarePsramCanAllocate(item.image.pixels.size())) {
                return false;
            }
            out = item.image;
            item.used = ++s_used;
            return true;
        }
    }
    // 内存未命中时尝试读取持久化缩略图；不存在或校验失败继续原有后台解码路径。
    uint64_t key = 0;
    std::string file_path;
    if (!ThumbDiskPath(path, width, height, fit, bytes, mtime, key, file_path)) {
        return false;
    }
    const uint32_t reclaim_generation = FirmwareMemoryReclaimGeneration();
    RasterImage loaded;
    if (!LoadListThumbnailDisk(file_path, width, height, fit, key, loaded)) {
        return false;
    }
    if (reclaim_generation != FirmwareMemoryReclaimGeneration()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(s_mutex);
    CheckMediumLocked();
    out = loaded;
    StoreLocked(path, width, height, fit, bytes, mtime, loaded);
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGD(TAG, "cache copy unavailable");
    return false;
}

bool ListThumbnailUnavailable(const char* path, size_t bytes, int64_t mtime) {
    if (!path) {
        return false;
    }
    std::lock_guard<std::mutex> lock(s_mutex);
    CheckMediumLocked();
    for (auto& item : s_cache) {
        if (item.path == path && item.bytes == bytes && item.mtime == mtime && item.image.empty()) {
            item.used = ++s_used;
            return true;
        }
    }
    return false;
}

void CacheListThumbnail(const char* path, int width, int height, size_t bytes, int64_t mtime,
                        const RasterImage& image, ThumbnailFit fit) try {
    if (!path) {
        return;
    }
    static FirmwareCacheReclaimer reclaimer(ReclaimListThumbnails, nullptr);
    FirmwarePrefetchScope prefetch(image.pixels.size());
    if (!prefetch.Valid()) {
        return;
    }
    bool stored = false;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        CheckMediumLocked();
        const uint32_t reclaim_generation = FirmwareMemoryReclaimGeneration();
        stored = StoreLocked(path, width, height, fit, bytes, mtime, image);
        if (reclaim_generation != FirmwareMemoryReclaimGeneration()) {
            s_reclaim_pending.store(false);
            std::vector<CachedListThumbnail>().swap(s_cache);
            stored = false;
        }
    }
    // 内存已接纳的有效缩略图同步落盘，跨会话与缓存淘汰后直接读取，不再重复解码原图。
    if (stored && !image.empty()) {
        SaveListThumbnailDisk(path, width, height, fit, bytes, mtime, image);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGD(TAG, "cache storage unavailable");
}

void ClearListThumbnailCache() {
    std::lock_guard<std::mutex> lock(s_mutex);
    std::vector<CachedListThumbnail>().swap(s_cache);
    s_mount_generation = SdAccessMountGeneration();
    s_reclaim_pending.store(false);
}

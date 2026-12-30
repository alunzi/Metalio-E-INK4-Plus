#include "book_normalize.h"
#include "book_normalize_internal.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#include "infra/storage/sd_paths.h"

#if defined(ESP_PLATFORM)
#include <esp_log.h>
static constexpr const char* TAG = "BookNormalize";
#define NORM_LOGI(...) ESP_LOGI(TAG, __VA_ARGS__)
#define NORM_LOGW(...) ESP_LOGW(TAG, __VA_ARGS__)
#else
#define NORM_LOGI(...) ((void)0)
#define NORM_LOGW(...) ((void)0)
#endif

// Implemented in mobi_normalize.cc / fb2_normalize.cc
NormStatus NormalizeMobiToEpub(IReadFile& src, const char* out_path, std::string& diagnostic,
                               const NormProgress& progress);
NormStatus NormalizeFb2ToEpub(IReadFile& src, const char* out_path, std::string& diagnostic,
                              const NormProgress& progress);

namespace {

// Bump when the generated EPUB layout/rule changes; old caches are ignored.
// v2：MOBI 目录过滤占位 "Table of Content(s)" 的修复会改变归一化产物；
// 版本号必须同步提升，否则设备会继续复用修复前生成的旧缓存 EPUB。
constexpr const char* kNormalizeCacheVersion = "v2";

uint64_t Fnv1a64(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

bool EnsureDir(const char* path) {
    if (!path || !path[0]) {
        return false;
    }
    std::string p(path);
    for (size_t i = 1; i <= p.size(); ++i) {
        if (i == p.size() || p[i] == '/') {
            const std::string sub = p.substr(0, i);
            if (sub.empty()) {
                continue;
            }
            if (mkdir(sub.c_str(), 0755) != 0 && errno != EEXIST) {
                struct stat st{};
                if (stat(sub.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
                    return false;
                }
            }
        }
    }
    return true;
}

std::string CacheDir() { return std::string(SD_PATH_BOOK_CACHE) + "/norm"; }

std::string CacheKeyPath(const char* source_path, BookFormat format, const struct stat& st) {
    std::string key = kNormalizeCacheVersion;
    key += '|';
    key += std::to_string(static_cast<int>(format));
    key += '|';
    key += std::to_string(static_cast<long long>(st.st_size));
    key += '|';
    key += std::to_string(static_cast<long long>(st.st_mtime));
    key += '|';
    key += source_path;
    char name[48];
    std::snprintf(name, sizeof(name), "%s-%016llx.epub", kNormalizeCacheVersion,
                  static_cast<unsigned long long>(Fnv1a64(key)));
    return CacheDir() + "/" + name;
}

bool FileUsable(const std::string& path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 100;
}

// 清理旧版本归一化缓存与上次中断留下的 .tmp：文件名现已带版本前缀，
// 旧固件生成的 16 位哈希文件（v1）可安全删除，不影响当前版本在用缓存。
void PruneStaleCache() {
    DIR* dir = opendir(CacheDir().c_str());
    if (dir == nullptr) {
        return;
    }
    const std::string prefix = std::string(kNormalizeCacheVersion) + "-";
    struct dirent* item = nullptr;
    while ((item = readdir(dir)) != nullptr) {
        const char* name = item->d_name;
        if (name[0] == '.') {
            continue;
        }
        const size_t len = std::strlen(name);
        const bool isTmp = len > 4 && std::strcmp(name + len - 4, ".tmp") == 0;
        const bool isEpub = len > 5 && std::strcmp(name + len - 5, ".epub") == 0;
        if (!isTmp && !(isEpub && std::strncmp(name, prefix.c_str(), prefix.size()) != 0)) {
            continue;
        }
        std::string path = CacheDir() + "/" + name;
        unlink(path.c_str());
    }
    closedir(dir);
}

}  // namespace

std::string BookNormalizeCachedEpubPath(const char* source_path, BookFormat format) {
    if (!source_path || !source_path[0] || !BookFormatNeedsNormalize(format)) {
        return {};
    }
    struct stat st{};
    if (stat(source_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        return {};
    }
    const std::string path = CacheKeyPath(source_path, format, st);
    return FileUsable(path) ? path : std::string{};
}

std::string BookNormalizeResolvePath(const char* source_path, BookFormat format,
                                     const BookNormalizeProgress& progress, BookNormalizeResult* result) {
    if (result) {
        *result = {};
    }
    if (!BookFormatNeedsNormalize(format)) {
        if (result) {
            result->ok = true;
        }
        return source_path ? std::string(source_path) : std::string{};
    }
    if (!source_path || !source_path[0]) {
        if (result) {
            result->message = "书籍路径为空";
        }
        return {};
    }
    struct stat st{};
    if (stat(source_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        if (result) {
            result->message = "无法读取原书文件";
        }
        return {};
    }
    const std::string out_path = CacheKeyPath(source_path, format, st);
    if (FileUsable(out_path)) {
        if (result) {
            result->ok = true;
        }
        return out_path;
    }
    if (!EnsureDir(CacheDir().c_str())) {
        if (result) {
            result->message = "无法创建阅读缓存目录";
        }
        return {};
    }
    static bool s_pruned = false;
    if (!s_pruned) {
        s_pruned = true;
        PruneStaleCache();
    }
    BookSourceFile file;
    if (!file.Open(source_path)) {
        if (result) {
            result->message = "无法打开原书文件";
        }
        return {};
    }
    const std::string tmp_path = out_path + ".tmp";
    unlink(tmp_path.c_str());
    const NormProgress internal_progress = [&](int percent) {
        if (progress) {
            progress(std::clamp(percent, 0, 100));
        }
    };
    std::string diagnostic;
    const NormStatus status = format == BookFormat::kMobi
                                  ? NormalizeMobiToEpub(file, tmp_path.c_str(), diagnostic, internal_progress)
                                  : NormalizeFb2ToEpub(file, tmp_path.c_str(), diagnostic, internal_progress);
    if (status != NormStatus::Ready) {
        unlink(tmp_path.c_str());
        if (result) {
            result->message = diagnostic.empty() ? "书籍转换失败" : diagnostic;
            result->unsupported = status == NormStatus::UnsupportedFormat;
        }
        NORM_LOGW("normalize failed fmt=%d status=%d msg=%s", static_cast<int>(format),
                  static_cast<int>(status), diagnostic.c_str());
        return {};
    }
    unlink(out_path.c_str());
    if (rename(tmp_path.c_str(), out_path.c_str()) != 0) {
        unlink(tmp_path.c_str());
        if (result) {
            result->message = "归一化结果落盘失败";
        }
        return {};
    }
    if (!FileUsable(out_path)) {
        unlink(out_path.c_str());
        if (result) {
            result->message = "归一化结果为空";
        }
        return {};
    }
    if (progress) {
        progress(100);
    }
    NORM_LOGI("normalize ok fmt=%d bytes=%lld out=%s", static_cast<int>(format),
              static_cast<long long>(st.st_size), out_path.c_str());
    if (result) {
        result->ok = true;
    }
    return out_path;
}

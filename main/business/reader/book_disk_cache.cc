#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <esp_log.h>
#include "book_disk_cache.h"
#include "infra/storage/sd_data_layout.h"

static constexpr const char* kCacheTag = "BookPageCache";
static std::atomic<uint32_t> s_cache_id{0};

#pragma pack(push, 1)
struct BookPageCacheHeader {
    char magic[4];       // "BPC1"
    uint32_t version;    // 序列化格式版本
    uint32_t layout_hash;
    uint32_t chapter;
    uint32_t page_count;
    uint64_t file_size;
    int64_t mtime;
};
#pragma pack(pop)

static constexpr uint32_t kPageCacheVersion = 1;
static constexpr uint64_t kMaxBookPageCacheBytes = 32 * 1024 * 1024; // 单书分页缓存上限

struct BookDiskCacheItemRecord {
    uint32_t source_chapter; // 原始正文编号
    uint64_t source_progress; // 累计内容位置
    uint32_t source_block, source_begin, source_end;  // 稳定正文位置
    uint32_t text_bytes, href_bytes;                  // 变长字段长度
    int32_t width, height;                            // 图片排版尺寸
    uint8_t kind, flags;                              // 内容类型及缩进、段距、章名标志
};

const Page& BookPageStore::operator[](size_t index) const {
    const size_t slot = index % kCacheSlots;
    if (cached_[slot] == index) {
        return cache_[slot];
    }
    auto& page = cache_[slot];
    page.items.clear();
    cached_[slot] = SIZE_MAX;
    if (!Good() || index >= count_ || !EnsureFile() ||
        std::fseek(fp_, static_cast<long>(offsets_[index]), SEEK_SET) != 0) {
        good_ = false;
        return page;
    }
    uint32_t n = 0;
    if (std::fread(&n, sizeof(n), 1, fp_) != 1 || n > 2048) {
        good_ = false;
        return page;
    }
    size_t payload = 0;
    try {
        for (uint32_t i = 0; i < n; ++i) {
            BookDiskCacheItemRecord rec{};
            if (std::fread(&rec, sizeof(rec), 1, fp_) != 1 || rec.text_bytes > 65536 || rec.href_bytes > 4096 ||
                rec.kind > static_cast<uint8_t>(ContentKind::kImage)) {
                good_ = false;
                break;
            }
            payload += rec.text_bytes + rec.href_bytes;
            if (payload > 256 * 1024) {
                good_ = false;
                break;
            }
            PageItem item;
            item.source_chapter = rec.source_chapter;
            item.source_progress = rec.source_progress;
            item.source_block = rec.source_block;
            item.source_begin = rec.source_begin;
            item.source_end = rec.source_end;
            item.kind = static_cast<ContentKind>(rec.kind);
            item.image_w = rec.width;
            item.image_h = rec.height;
            item.para_indent = rec.flags & 1;
            item.para_gap_before = rec.flags & 2;
            item.chapter_title = rec.flags & 4;
            item.justify = rec.flags & 8;
            item.hyphenated = rec.flags & 16;
            item.centered = rec.flags & 32;
            item.text.resize(rec.text_bytes);
            item.image_href.resize(rec.href_bytes);
            if (std::fread(item.text.data(), 1, rec.text_bytes, fp_) != rec.text_bytes ||
                std::fread(item.image_href.data(), 1, rec.href_bytes, fp_) != rec.href_bytes) {
                good_ = false;
                break;
            }
            page.items.push_back(std::move(item));
        }
    } catch (const std::bad_alloc&) {
        error_ = BookReadError::kNoMemory;
        good_ = false;
    }
    if (Good()) {
        cached_[slot] = index;
    } else {
        page.items.clear();
    }
    return page;
}

bool BookPageStore::CloneReadOnly(BookPageStore& out) const {
    out.clear();
    out.read_only_ = true;
    out.path_ = path_;
    out.count_ = count_;
    out.good_ = Good() && offsets_.CloneReadOnly(out.offsets_, count_) && out.EnsureFile();
    return out.Good();
}

bool BookPageStore::EnsureFile() const {
    if (!fp_ && !path_.empty()) {
        fp_ = std::fopen(path_.c_str(), read_only_ || finished_ ? "rb" : "r+b");
        if (fp_ != nullptr && io_buf_ == nullptr) {
            // 页记录常为多次小 fread，指向 PSRAM 的较大缓冲可减少 SD 小块读事务。
            io_buf_ = static_cast<char*>(heap_caps_malloc(kIoBufferBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (io_buf_ != nullptr && std::setvbuf(fp_, io_buf_, _IOFBF, kIoBufferBytes) != 0) {
                heap_caps_free(io_buf_);
                io_buf_ = nullptr;
            }
        }
    }
    return fp_ != nullptr;
}

bool BookPageStore::Detach() const {
    bool ok = offsets_.Detach();
    if (fp_) {
        if (std::fclose(fp_) != 0) {
            ok = false;
        }
        fp_ = nullptr;
    }
    if (io_buf_) {
        heap_caps_free(io_buf_);
        io_buf_ = nullptr;
    }
    if (!ok) {
        good_ = false;
    }
    return ok && good_;
}

void BookPageStore::clear() {
    if (fp_) {
        std::fclose(fp_);
    }
    fp_ = nullptr;
    if (io_buf_) {
        heap_caps_free(io_buf_);
        io_buf_ = nullptr;
    }
    if (!read_only_ && !path_.empty()) {
        std::remove(path_.c_str());
    }
    path_.clear();
    offsets_.Reset();
    count_ = 0;
    good_ = true;
    error_ = BookReadError::kNone;
    count_only_ = false;
    read_only_ = false;
    finished_ = false;
    for (int i = 0; i < kCacheSlots; ++i) {
        cache_[i] = Page{};
        cached_[i] = SIZE_MAX;
    }
}

void BookPageStore::swap(BookPageStore& other) noexcept {
    using std::swap;
    swap(fp_, other.fp_);
    swap(io_buf_, other.io_buf_);
    swap(path_, other.path_);
    offsets_.Swap(other.offsets_);
    swap(count_, other.count_);
    swap(good_, other.good_);
    swap(error_, other.error_);
    swap(count_only_, other.count_only_);
    swap(read_only_, other.read_only_);
    swap(finished_, other.finished_);
    for (int i = 0; i < kCacheSlots; ++i) {
        swap(cache_[i], other.cache_[i]);
        swap(cached_[i], other.cached_[i]);
    }
}

bool BookPageStore::Open(const std::string& book_path, bool count_only) {
    clear();
    count_only_ = count_only;
    if (count_only) {
        return true;
    }
    path_ = SdDataBookWorkPath("rpages", s_cache_id.fetch_add(1));
    if (path_.empty()) {
        return good_ = false;
    }
    fp_ = std::fopen(path_.c_str(), "w+b");
    if (fp_) {
        // 预留持久化缓存文件头，使页数据偏移从一开始就是最终文件内的绝对偏移。
        const BookPageCacheHeader placeholder{};
        if (std::fwrite(&placeholder, sizeof(placeholder), 1, fp_) != 1) {
            std::fclose(fp_);
            fp_ = nullptr;
            std::remove(path_.c_str());
            return good_ = false;
        }
    }
    good_ = fp_ && offsets_.Reserve(path_ + ".idx", 1);
    return good_;
}

bool BookPageStore::OpenCached(const std::string& base_path, const CacheMeta& expected) {
    clear();
    if (base_path.empty()) {
        return false;
    }
    const std::string data_path = base_path + ".bin";
    const std::string idx_path = base_path + ".idx";
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(data_path.c_str(), "rb"), &std::fclose);
    if (!file) {
        return false;
    }
    BookPageCacheHeader hdr{};
    const bool valid = std::fread(&hdr, sizeof(hdr), 1, file.get()) == 1 &&
                       std::memcmp(hdr.magic, "BPC1", 4) == 0 && hdr.version == kPageCacheVersion &&
                       hdr.layout_hash == expected.layout_hash && hdr.chapter == expected.chapter &&
                       hdr.file_size == expected.file_size && hdr.mtime == expected.mtime &&
                       hdr.page_count > 0 && hdr.page_count < 100000;
    file.reset();
    if (!valid || !offsets_.OpenReadOnly(idx_path, 0, hdr.page_count) || !offsets_.Good()) {
        offsets_.Reset();
        ESP_LOGI(kCacheTag, "[TURN] pgcache open miss chapter=%u hash=%08x valid=%d",
                 static_cast<unsigned>(expected.chapter), static_cast<unsigned>(expected.layout_hash),
                 valid ? 1 : 0);
        return false;
    }
    path_ = data_path;
    count_ = hdr.page_count;
    read_only_ = true;
    finished_ = true;
    good_ = EnsureFile() && offsets_.Good();
    ESP_LOGI(kCacheTag, "[TURN] pgcache open hit chapter=%u pages=%u hash=%08x",
             static_cast<unsigned>(hdr.chapter), static_cast<unsigned>(hdr.page_count),
             static_cast<unsigned>(hdr.layout_hash));
    return good_;
}

bool BookPageStore::CommitCached(const std::string& book_path, const std::string& base_path, const CacheMeta& meta) {
    if (base_path.empty() || count_only_ || read_only_ || !Good() || path_.empty()) {
        return false;
    }
    if (!finished_ && !Finish()) {
        return false;
    }
    if (!Detach()) {
        return false;
    }
    const std::string tmp_data = path_;
    const std::string tmp_idx = offsets_.Path();
    if (tmp_idx.empty() || count_ == 0 || count_ > UINT32_MAX) {
        return false;
    }
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(tmp_data.c_str(), "r+b"), &std::fclose);
    if (!file) {
        return false;
    }
    BookPageCacheHeader hdr{};
    std::memcpy(hdr.magic, "BPC1", 4);
    hdr.version = kPageCacheVersion;
    hdr.layout_hash = meta.layout_hash;
    hdr.chapter = meta.chapter;
    hdr.page_count = static_cast<uint32_t>(count_);
    hdr.file_size = meta.file_size;
    hdr.mtime = meta.mtime;
    const bool wrote = std::fseek(file.get(), 0, SEEK_SET) == 0 &&
                       std::fwrite(&hdr, sizeof(hdr), 1, file.get()) == 1 && std::fflush(file.get()) == 0;
    file.reset();
    if (!wrote) {
        return false;
    }
    const std::string data_path = base_path + ".bin";
    const std::string idx_path = base_path + ".idx";
    // 旧缓存可能正被其它导航游标只读打开：先 unlink 再发布新版本，不影响已有句柄。
    std::remove(data_path.c_str());
    std::remove(idx_path.c_str());
    if (std::rename(tmp_data.c_str(), data_path.c_str()) != 0) {
        ESP_LOGW(kCacheTag, "[TURN] pgcache commit fail stage=data chapter=%u errno=%d",
                 static_cast<unsigned>(meta.chapter), errno);
        return false;
    }
    if (std::rename(tmp_idx.c_str(), idx_path.c_str()) != 0) {
        std::remove(data_path.c_str());
        ESP_LOGW(kCacheTag, "[TURN] pgcache commit fail stage=index chapter=%u errno=%d",
                 static_cast<unsigned>(meta.chapter), errno);
        return false;
    }
    path_ = data_path;
    offsets_.AdoptReadOnly(idx_path);
    read_only_ = true;
    SdDataPruneBookPageCache(book_path.c_str(), kMaxBookPageCacheBytes);
    ESP_LOGI(kCacheTag, "[TURN] pgcache commit ok chapter=%u pages=%u hash=%08x",
             static_cast<unsigned>(meta.chapter), static_cast<unsigned>(count_),
             static_cast<unsigned>(meta.layout_hash));
    return true;
}

bool BookPageStore::Push(Page&& page) {
    if (!Good() || finished_ || count_ >= INT_MAX) {
        return false;
    }
    if (count_only_) {
        ++count_;
        return true;
    }
    if (!EnsureFile() || std::fseek(fp_, 0, SEEK_END) != 0) {
        return good_ = false;
    }
    const long off = std::ftell(fp_);
    if (off < 0 || !offsets_.Reserve(path_ + ".idx", count_ + 1)) {
        return good_ = false;
    }
    offsets_[count_] = static_cast<uint32_t>(off);
    const uint32_t n = page.items.size();
    if (std::fwrite(&n, sizeof(n), 1, fp_) != 1) {
        return good_ = false;
    }
    for (const auto& item : page.items) {
        BookDiskCacheItemRecord rec{item.source_chapter,
                                    item.source_progress,
                                    item.source_block,
                                    item.source_begin,
                                    item.source_end,
                                    static_cast<uint32_t>(item.text.size()),
                                    static_cast<uint32_t>(item.image_href.size()),
                                    item.image_w,
                                    item.image_h,
                                    static_cast<uint8_t>(item.kind),
                                    static_cast<uint8_t>(item.para_indent | (item.para_gap_before << 1) |
                                                         (item.chapter_title << 2) | (item.justify << 3) |
                                                         (item.hyphenated << 4) | (item.centered << 5))};
        if (std::fwrite(&rec, sizeof(rec), 1, fp_) != 1 ||
            std::fwrite(item.text.data(), 1, rec.text_bytes, fp_) != rec.text_bytes ||
            std::fwrite(item.image_href.data(), 1, rec.href_bytes, fp_) != rec.href_bytes) {
            return good_ = false;
        }
    }
    ++count_;
    return true;
}

bool BookPageStore::Finish() {
    if (count_only_) {
        return Good();
    }
    // 先关闭两个写句柄，再允许独立导航游标以只读方式借用。
    const bool opened = fp_ != nullptr;
    const bool index_finished = offsets_.Finish();
    const bool closed = Detach();
    if (!opened || !index_finished || !closed) {
        good_ = false;
        return false;
    }
    finished_ = true;
    return true;
}

bool BookPageStore::TakeReadCache(BookPageStore& other) {
    if (path_ != other.path_ || count_ != other.count_ || !other.Good()) {
        return false;
    }
    for (int i = 0; i < kCacheSlots; ++i) {
        cache_[i].items.swap(other.cache_[i].items);
        std::swap(cached_[i], other.cached_[i]);
    }
    return true;
}

#include "book_normalize_internal.h"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

#if defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif


#if defined(ESP_PLATFORM)
static constexpr const char* TAG = "BookNormalize";
#define NORM_LOGI(...) ESP_LOGI(TAG, __VA_ARGS__)
#define NORM_LOGW(...) ESP_LOGW(TAG, __VA_ARGS__)
#else
#define NORM_LOGI(...) ((void)0)
#define NORM_LOGW(...) ((void)0)
#endif

// ---------------------------------------------------------------------------
// Platform helpers
// ---------------------------------------------------------------------------

void* NormBigAlloc(size_t bytes) {
    if (bytes == 0) {
        return nullptr;
    }
#if defined(ESP_PLATFORM)
    if (void* p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) {
        return p;
    }
    return heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
#else
    return std::malloc(bytes);
#endif
}

void NormBigFree(void* p) {
    if (!p) {
        return;
    }
#if defined(ESP_PLATFORM)
    heap_caps_free(p);
#else
    std::free(p);
#endif
}

void NormBigGrowCopy(void* old, size_t old_bytes, size_t new_bytes, void** out) {
    void* q = NormBigAlloc(new_bytes);
    if (q && old && old_bytes) {
        std::memcpy(q, old, old_bytes);
    }
    if (q) {
        NormBigFree(old);
    }
    *out = q;
}

namespace booknorm {
std::string EscapeXml(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c; break;
        }
    }
    return out;
}
}  // namespace booknorm

// ---------------------------------------------------------------------------
// Source file
// ---------------------------------------------------------------------------

BookSourceFile::~BookSourceFile() { Close(); }

bool BookSourceFile::Open(const char* path) {
    Close();
    if (!path || !path[0]) {
        return false;
    }
    fp_ = std::fopen(path, "rb");
    if (!fp_) {
        return false;
    }
    if (std::fseek(fp_, 0, SEEK_END) != 0) {
        Close();
        return false;
    }
    const long end = std::ftell(fp_);
    if (end <= 0) {
        Close();
        return false;
    }
    size_ = static_cast<uint64_t>(end);
    std::fseek(fp_, 0, SEEK_SET);
    return true;
}

void BookSourceFile::Close() {
    if (fp_) {
        std::fclose(fp_);
        fp_ = nullptr;
    }
    size_ = 0;
}

int32_t BookSourceFile::readAt(uint64_t offset, void* data, uint32_t size) {
    if (!fp_ || !data) {
        return -1;
    }
    if (offset > size_ || size > size_ - offset) {
        return -1;
    }
    if (size == 0) {
        return 0;
    }
    if (std::fseek(fp_, static_cast<long>(offset), SEEK_SET) != 0) {
        return -1;
    }
    const size_t n = std::fread(data, 1, size, fp_);
    if (n == 0 && std::ferror(fp_)) {
        return -1;
    }
    return static_cast<int32_t>(n);
}

// ---------------------------------------------------------------------------
// Stored ZIP writer
// ---------------------------------------------------------------------------

namespace booknorm {

ZipWriter::ZipWriter(const char* path) {
    fp_ = path ? std::fopen(path, "wb") : nullptr;
    if (fp_) {
        static char buf[16 * 1024];
        std::setvbuf(fp_, buf, _IOFBF, sizeof(buf));
    }
}

ZipWriter::~ZipWriter() {
    if (fp_) {
        std::fclose(fp_);
        fp_ = nullptr;
    }
}

bool ZipWriter::start() { return fp_ != nullptr; }

bool ZipWriter::raw(const uint8_t* data, size_t size) {
    if (!fp_ || failed_) {
        return false;
    }
    if (size > kOutputLimit - total_) {
        failed_ = true;
        return false;
    }
    if (size && std::fwrite(data, 1, size, fp_) != size) {
        failed_ = true;
        return false;
    }
    total_ += static_cast<uint32_t>(size);
    return true;
}

bool ZipWriter::begin(const std::string& name, const std::string& mime) {
    if (failed_ || active_ || entries.size() >= kEntryCount || name.size() > 300) {
        return false;
    }
    for (const auto& e : entries) {
        if (e.name == name) {
            return false;
        }
    }
    current_ = ZipEntry{};
    current_.name = name;
    current_.mime = mime;
    current_.offset = total_;
    crc_ = crc32(0L, Z_NULL, 0);
    std::vector<uint8_t> h;
    le(h, 0x04034b50u);
    le(h, uint16_t(20));
    le(h, uint16_t(0x0008));  // data descriptor
    le(h, uint16_t(0));       // stored
    le(h, uint16_t(0));
    le(h, uint16_t(0));
    le(h, uint32_t(0));
    le(h, uint32_t(0));
    le(h, uint32_t(0));
    le(h, static_cast<uint16_t>(name.size()));
    le(h, uint16_t(0));
    h.insert(h.end(), name.begin(), name.end());
    active_ = raw(h.data(), h.size());
    return active_;
}

bool ZipWriter::write(const void* data, size_t size) {
    if (!active_ || failed_) {
        return false;
    }
    if (size > kEntryLimit - current_.size) {
        failed_ = true;
        return false;
    }
    const auto* p = static_cast<const uint8_t*>(data);
    if (size) {
        crc_ = crc32(crc_, p, static_cast<uInt>(size));
        if (!raw(p, size)) {
            return false;
        }
        current_.size += static_cast<uint32_t>(size);
    }
    return true;
}

bool ZipWriter::end() {
    if (!active_ || failed_) {
        return false;
    }
    current_.crc = static_cast<uint32_t>(crc_);
    std::vector<uint8_t> d;
    le(d, 0x08074b50u);
    le(d, current_.crc);
    le(d, current_.size);
    le(d, current_.size);
    if (!raw(d.data(), d.size())) {
        return false;
    }
    entries.push_back(current_);
    active_ = false;
    return true;
}

bool ZipWriter::finish() {
    if (failed_ || active_ || entries.size() > 0xFFFF) {
        return false;
    }
    const uint32_t cd_start = total_;
    for (const auto& e : entries) {
        std::vector<uint8_t> h;
        le(h, 0x02014b50u);
        le(h, uint16_t(20));
        le(h, uint16_t(20));
        le(h, uint16_t(0x0008));
        le(h, uint16_t(0));
        le(h, uint16_t(0));
        le(h, uint16_t(0));
        le(h, e.crc);
        le(h, e.size);
        le(h, e.size);
        le(h, static_cast<uint16_t>(e.name.size()));
        le(h, uint16_t(0));
        le(h, uint16_t(0));
        le(h, uint16_t(0));
        le(h, uint16_t(0));
        le(h, uint32_t(0));
        le(h, e.offset);
        h.insert(h.end(), e.name.begin(), e.name.end());
        if (!raw(h.data(), h.size())) {
            return false;
        }
    }
    const uint32_t cd_size = total_ - cd_start;
    std::vector<uint8_t> eocd;
    le(eocd, 0x06054b50u);
    le(eocd, uint16_t(0));
    le(eocd, uint16_t(0));
    le(eocd, static_cast<uint16_t>(entries.size()));
    le(eocd, static_cast<uint16_t>(entries.size()));
    le(eocd, cd_size);
    le(eocd, cd_start);
    le(eocd, uint16_t(0));
    if (!raw(eocd.data(), eocd.size())) {
        return false;
    }
    if (std::fflush(fp_) != 0 || std::ferror(fp_)) {
        failed_ = true;
        return false;
    }
    std::fclose(fp_);
    fp_ = nullptr;
    return !failed_;
}

}  // namespace booknorm

// ---------------------------------------------------------------------------
// Image probe (JPEG / PNG only; GIF dropped because the device decoder lacks it)
// ---------------------------------------------------------------------------

namespace {

uint16_t Be16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
uint32_t Be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

bool ReadAtChecked(IReadFile& file, uint64_t at, void* data, uint32_t count) {
    auto* p = static_cast<uint8_t*>(data);
    while (count) {
        const int32_t n = file.readAt(at, p, count);
        if (n <= 0 || static_cast<uint32_t>(n) > count) {
            return false;
        }
        at += n;
        p += n;
        count -= static_cast<uint32_t>(n);
    }
    return true;
}

struct ImageProbeInternal {
    uint32_t kind = 0;  // 1 jpeg, 2 png
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t components = 0;
};

EngineStatus ParseJpegHeader(const uint8_t* d, size_t n, ImageProbeInternal& out) {
    if (n < 4 || d[0] != 0xff || d[1] != 0xd8) {
        return EngineStatus::InvalidBook;
    }
    size_t i = 2;
    while (i + 4 <= n) {
        if (d[i] != 0xff) {
            ++i;
            continue;
        }
        const uint8_t marker = d[i + 1];
        if (marker == 0xff) {
            ++i;
            continue;
        }
        if (marker == 0xd8 || marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) {
            i += 2;
            continue;
        }
        if (marker == 0xda) {
            break;  // start of scan before SOF
        }
        if (i + 4 > n) {
            break;
        }
        const uint16_t len = Be16(d + i + 2);
        if (len < 2) {
            return EngineStatus::InvalidBook;
        }
        const bool sof = (marker >= 0xc0 && marker <= 0xc3) || (marker >= 0xc5 && marker <= 0xc7) ||
                         (marker >= 0xc9 && marker <= 0xcb) || (marker >= 0xcd && marker <= 0xcf);
        if (sof) {
            if (len < 8 || i + 2 + len > n) {
                return EngineStatus::InvalidBook;
            }
            const uint8_t precision = d[i + 4];
            out.height = Be16(d + i + 5);
            out.width = Be16(d + i + 7);
            out.components = d[i + 9];
            if (precision != 8 && precision != 12) {
                return EngineStatus::UnsupportedFormat;
            }
            if (out.components != 1 && out.components != 3 && out.components != 4) {
                return EngineStatus::UnsupportedFormat;
            }
            out.kind = 1;
            return EngineStatus::Ready;
        }
        if (i + 2 + len > n) {
            break;
        }
        i += 2 + len;
    }
    return EngineStatus::InvalidBook;
}

EngineStatus ParsePngHeader(const uint8_t* d, size_t n, ImageProbeInternal& out) {
    static constexpr uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (n < 33 || std::memcmp(d, sig, 8) != 0) {
        return EngineStatus::InvalidBook;
    }
    if (Be32(d + 8) != 13 || std::memcmp(d + 12, "IHDR", 4) != 0) {
        return EngineStatus::InvalidBook;
    }
    const uint32_t expected = static_cast<uint32_t>(
        crc32(crc32(0L, Z_NULL, 0), d + 12, 17));
    if (expected != Be32(d + 29)) {
        return EngineStatus::InvalidBook;
    }
    out.width = Be32(d + 16);
    out.height = Be32(d + 20);
    out.components = 4;
    out.kind = 2;
    return EngineStatus::Ready;
}
}  // namespace

NormStatus ProbeBookImage(IReadFile& file, uint64_t at, uint32_t bytes, ImageProbeResult& out) {
    if (bytes < 13) {
        return EngineStatus::InvalidBook;
    }
    if (bytes > 16u * 1024u * 1024u) {
        return EngineStatus::OutOfMemory;
    }
    std::vector<uint8_t> head(std::min<uint32_t>(bytes, 64u * 1024u));
    if (!ReadAtChecked(file, at, head.data(), static_cast<uint32_t>(head.size()))) {
        return EngineStatus::StorageError;
    }
    ImageProbeInternal info;
    EngineStatus st = EngineStatus::InvalidBook;
    if (head.size() >= 2 && head[0] == 0xff && head[1] == 0xd8) {
        st = ParseJpegHeader(head.data(), head.size(), info);
    } else if (head.size() >= 8 && head[0] == 0x89 && head[1] == 'P') {
        st = ParsePngHeader(head.data(), head.size(), info);
    } else {
        return EngineStatus::UnsupportedFormat;
    }
    if (st != EngineStatus::Ready) {
        return st;
    }
    const uint64_t count = uint64_t(info.width) * info.height;
    if (!count || info.width > 4096 || info.height > 4096 || count > 8u * 1024u * 1024u) {
        return EngineStatus::OutOfMemory;
    }
    // Tail terminal-marker validation, tolerating zero/FF padding after EOI/IEND.
    const uint32_t tail_len = static_cast<uint32_t>(std::min<uint64_t>(bytes, 256));
    std::vector<uint8_t> tail(tail_len);
    if (!ReadAtChecked(file, at + bytes - tail_len, tail.data(), tail_len)) {
        return EngineStatus::StorageError;
    }
    bool found = false;
    if (info.kind == 2) {
        static constexpr uint8_t png_end[12] = {0, 0, 0, 0, 'I', 'E', 'N', 'D', 174, 66, 96, 130};
        if (tail_len >= 12) {
            for (size_t i = tail_len - 12;; --i) {
                if (std::memcmp(tail.data() + i, png_end, 12) == 0) {
                    found = true;
                    break;
                }
                if (i == 0) {
                    break;
                }
            }
        }
    } else {
        if (tail_len >= 2) {
            for (size_t i = tail_len - 2;; --i) {
                if (tail[i] == 0xff && tail[i + 1] == 0xd9) {
                    found = true;
                    break;
                }
                if (i == 0) {
                    break;
                }
            }
        }
    }
    if (!found) {
        return EngineStatus::InvalidBook;
    }
    out.mime = info.kind == 2 ? "image/png" : "image/jpeg";
    out.width = info.width;
    out.height = info.height;
    return EngineStatus::Ready;
}

// ---------------------------------------------------------------------------
// Inline style parser (subset used by MOBI sanitizer)
// ---------------------------------------------------------------------------

namespace {
bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }
std::string LowerTrim(std::string_view s) {
    while (!s.empty() && IsSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && IsSpace(s.back())) s.remove_suffix(1);
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}
int ParseNumberPrefix(const std::string& v, bool* ok) {
    const char* p = v.c_str();
    char* end = nullptr;
    const double d = std::strtod(p, &end);
    *ok = end != p;
    return static_cast<int>(std::lround(d));
}
}  // namespace

InlineStyle ParseBookInlineStyle(const char* text) {
    InlineStyle out;
    if (!text) {
        return out;
    }
    const std::string_view all(text);
    size_t pos = 0;
    while (pos < all.size()) {
        size_t semi = all.find(';', pos);
        if (semi == std::string_view::npos) {
            semi = all.size();
        }
        const std::string_view decl = all.substr(pos, semi - pos);
        pos = semi + 1;
        const size_t colon = decl.find(':');
        if (colon == std::string_view::npos) {
            continue;
        }
        const std::string prop = LowerTrim(decl.substr(0, colon));
        const std::string value = LowerTrim(decl.substr(colon + 1));
        if (prop == "font-weight") {
            if (value == "bold" || value == "bolder") {
                out.weightBold = 1;
            } else if (value == "normal" || value == "lighter") {
                out.weightBold = 0;
            } else {
                bool ok = false;
                const int n = ParseNumberPrefix(value, &ok);
                if (ok) {
                    out.weightBold = n >= 600 ? 1 : 0;
                }
            }
        } else if (prop == "font-style") {
            if (value == "italic" || value == "oblique") {
                out.styleItalic = 1;
            } else if (value == "normal") {
                out.styleItalic = 0;
            }
        } else if (prop == "text-decoration" || prop == "text-decoration-line") {
            if (value.find("underline") != std::string::npos) {
                out.underline = 1;
            } else if (value == "none") {
                out.underline = 0;
            }
        } else if (prop == "text-indent") {
            bool ok = false;
            const int n = ParseNumberPrefix(value, &ok);
            if (ok && n >= 0 && n <= 2000) {
                if (value.find("em") != std::string::npos) {
                    out.textIndentPct = static_cast<int16_t>(n * 100);
                } else if (value.find("px") != std::string::npos) {
                    out.textIndentPct = static_cast<int16_t>(std::min(2000, n * 100 / 16));
                } else {
                    out.textIndentPct = static_cast<int16_t>(n * 100);
                }
            }
        } else if (prop == "text-align") {
            if (value == "center") {
                out.align = InlineTextAlign::kCenter;
            } else if (value == "right") {
                out.align = InlineTextAlign::kRight;
            } else if (value == "left") {
                out.align = InlineTextAlign::kLeft;
            }
        }
    }
    return out;
}


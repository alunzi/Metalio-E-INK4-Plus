#pragma once

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <string_view>
#include <vector>
#include <zlib.h>

// Internal platform helpers shared by the MOBI/AZW3 and FB2 normalizers.
// The normalizers translate a source book into a private, disposable stored
// EPUB in the reading cache; the existing EPUB reader is the only consumer.

enum class NormStatus : uint8_t {
    Ready = 0,
    UnsupportedFormat,  // DRM / unknown compression / unsupported structure
    InvalidBook,
    OutOfMemory,
    StorageError,
};

// Kept name-compatible with the Y1 normalizer sources.
using EngineStatus = NormStatus;

class IReadFile {
public:
    virtual ~IReadFile() = default;
    virtual int32_t readAt(uint64_t offset, void* data, uint32_t size) = 0;
    virtual uint64_t size() const = 0;
};

class BookSourceFile final : public IReadFile {
public:
    BookSourceFile() = default;
    ~BookSourceFile() override;
    BookSourceFile(const BookSourceFile&) = delete;
    BookSourceFile& operator=(const BookSourceFile&) = delete;

    /** @brief 打开原始书籍文件并记录大小，失败返回 false */
    bool Open(const char* path);
    void Close();

    int32_t readAt(uint64_t offset, void* data, uint32_t size) override;
    uint64_t size() const override { return size_; }

private:
    FILE* fp_ = nullptr;
    uint64_t size_ = 0;
};

using NormProgress = std::function<void(int percent)>;

// Supported-image sniffing for normalizer validation (JPEG / PNG only).
// The device image pipeline decodes JPEG/PNG; other embedded images are
// dropped from the generated XHTML/package instead of failing the whole book.
struct ImageProbeResult {
    std::string mime;
    uint32_t width = 0;
    uint32_t height = 0;
};

/** @brief 从原始文件区间读取并校验一张内嵌图（JPEG/PNG），返回可画状态 */
NormStatus ProbeBookImage(IReadFile& file, uint64_t at, uint32_t bytes, ImageProbeResult& out);

void NormBigFree(void* p);
void* NormBigAlloc(size_t bytes);
void NormBigGrowCopy(void* old, size_t old_bytes, size_t new_bytes, void** out);

// Inline style subset used by the MOBI HTML sanitizer.
enum class InlineTextAlign : int8_t { kInherit = 0, kLeft, kRight, kCenter };
struct InlineStyle {
    int8_t weightBold = -1;      // -1 unset, 0 normal, 1 bold
    int8_t styleItalic = -1;     // -1 unset, 0 normal, 1 italic
    int8_t underline = -1;       // -1 unset, 0 none, 1 underline
    int16_t textIndentPct = -1;  // -1 unset; percent of em
    InlineTextAlign align = InlineTextAlign::kInherit;
};
InlineStyle ParseBookInlineStyle(const char* text);

// Forward declaration of the output zip writer used by normalizers.
namespace booknorm {

inline constexpr uint32_t kOutputLimit = 256u * 1024u * 1024u;
inline constexpr uint32_t kEntryLimit = 16u * 1024u * 1024u;
inline constexpr size_t kEntryCount = 4096;

struct ZipEntry {
    std::string name;
    std::string mime;
    uint32_t crc = 0;
    uint32_t size = 0;
    uint32_t offset = 0;
};

// Sequential stored ZIP with data descriptors, writes straight to a FILE*.
class ZipWriter {
public:
    explicit ZipWriter(const char* path);
    ~ZipWriter();

    ZipWriter(const ZipWriter&) = delete;
    ZipWriter& operator=(const ZipWriter&) = delete;

    bool start();
    bool begin(const std::string& name, const std::string& mime);
    bool write(const void* data, size_t size);
    bool write(const std::string& data) { return write(data.data(), data.size()); }
    bool end();
    bool add(const std::string& name, const std::string& mime, const std::string& value) {
        return begin(name, mime) && write(value) && end();
    }
    bool finish();

    uint64_t bytes() const { return total_; }
    std::vector<ZipEntry> entries;

private:
    template <class T>
    static void le(std::vector<uint8_t>& bytes, T value) {
        for (size_t i = 0; i < sizeof(T); ++i) {
            bytes.push_back(static_cast<uint8_t>(value >> (8 * i)));
        }
    }
    bool raw(const uint8_t* data, size_t size);
    bool rawString(const std::string& s) {
        return raw(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    }

    FILE* fp_ = nullptr;
    uint32_t total_ = 0;
    ZipEntry current_;
    uLong crc_ = 0;
    bool active_ = false;
    bool failed_ = false;
};

// Shared helper: write a UTF-8 string as XML text/attribute-escaped output.
std::string EscapeXml(std::string_view s);

}  // namespace booknorm

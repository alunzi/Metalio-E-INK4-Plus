#include "book_normalize_internal.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string_view>
#include <map>
#include <set>

#if defined(ESP_PLATFORM)
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

// Ported from lenmory_y1 firmware/reader_engine/MobiNormalizer.cpp.
// Adaptations for Metalio: writes a private stored EPUB for the existing EPUB
// reader instead of FreeInkBook caches; no progress-marker sidecar, no legacy
// second layout pass, no GIF (device image pipeline lacks a GIF decoder).

using booknorm::ZipWriter;

namespace {

inline constexpr std::size_t kMobiMaxParts = 120;
inline constexpr uint32_t kMobiMaxPartBytes = 64 * 1024;
inline constexpr uint32_t kMobiMinPartBytes = 512;
inline constexpr std::uint64_t kMobiInputLimit = 256ull * 1024ull * 1024ull;

inline constexpr std::size_t kMaxBodyImages = 2048;
inline constexpr std::uint64_t kMaxBookPixels = 2ull * 1024 * 1024 * 1024;

const NormProgress* s_progress = nullptr;

inline void mobiCooperate() {
#if defined(ESP_PLATFORM)
    static unsigned ticks = 0;
    if ((++ticks & 31u) == 0) {
        vTaskDelay(1);
    }
#endif
}

// 进度上报：按输出字节估算，变化 >=1% 才回调；中途可夹杂读原文件进度。
inline void mobiProgress(uint64_t written, uint64_t total) {
    if (!s_progress || !total) {
        return;
    }
    static int last = -1;
    int pct = static_cast<int>(written * 100ull / total);
    if (pct < 0) pct = 0;
    if (pct > 99) pct = 99;
    if (pct != last) {
        last = pct;
        (*s_progress)(pct);
    }
}

constexpr uint32_t textLimit = 8 * 1024 * 1024, recordLimit = 8192;
uint16_t be16(const uint8_t* p) { return uint16_t(uint16_t(p[0]) << 8 | p[1]); }
uint32_t be32(const uint8_t* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}
bool readExact(IReadFile& f, uint64_t at, void* data, uint32_t count) {
    auto* p = static_cast<uint8_t*>(data);
    while (count) {
        const int32_t n = f.readAt(at, p, count);
        if (n <= 0 || uint32_t(n) > count) return false;
        at += n;
        p += n;
        count -= n;
    }
    return true;
}
bool xmlCodepoint(uint32_t cp) {
    return cp == 9 || cp == 10 || cp == 13 ||
           (cp >= 32 && cp <= 0x10ffff && !(cp >= 0xd800 && cp <= 0xdfff) && cp != 0xfffe && cp != 0xffff);
}
void utf8(std::string& out, uint32_t cp) {
    if (cp < 128) out += char(cp);
    else if (cp < 2048) { out += char(0xc0 | (cp >> 6)); out += char(0x80 | (cp & 63)); }
    else if (cp < 65536) { out += char(0xe0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 63)); out += char(0x80 | (cp & 63)); }
    else { out += char(0xf0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 63)); out += char(0x80 | ((cp >> 6) & 63)); out += char(0x80 | (cp & 63)); }
}
std::string escaped(std::string_view s) {
    std::string out;
    for (char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '\"') out += "&quot;";
        else out += c;
    }
    return out;
}
bool white(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
bool number(std::string_view s, uint32_t& n) {
    if (s.empty() || s.size() > 10) return false;
    n = 0;
    for (char c : s) {
        if (c < '0' || c > '9' || n > (UINT32_MAX - uint32_t(c - '0')) / 10) return false;
        n = n * 10 + uint32_t(c - '0');
    }
    return true;
}
std::string imageName(uint32_t index) { return "image-" + std::to_string(index); }

// 归一化阶段只做有界格式/尺寸/结束标记检查（JPEG/PNG；设备无 GIF 解码）。
EngineStatus validateImage(IReadFile& file, uint32_t at, uint32_t bytes, std::string& mime, uint64_t& pixels) {
    ImageProbeResult probe;
    const EngineStatus st = ProbeBookImage(file, at, bytes, probe);
    if (st != EngineStatus::Ready) {
        return st;
    }
    const uint64_t count = uint64_t(probe.width) * probe.height;
    if (!count || pixels + count > kMaxBookPixels) {
        return EngineStatus::OutOfMemory;
    }
    pixels += count;
    mime = probe.mime;
    return EngineStatus::Ready;
}

// Decoder state deliberately survives text-record boundaries, including UTF-8
// sequences split by the publisher. No locale-dependent conversion or guessing.
class TextDecoder {
 public:
  explicit TextDecoder(uint32_t encoding):encoding_(encoding){}
  bool push(uint8_t b,std::string& out){
    static constexpr uint16_t cp1252[32]={0x20ac,0,0x201a,0x192,0x201e,0x2026,0x2020,0x2021,0x2c6,0x2030,0x160,0x2039,0x152,0,0x17d,0,
      0,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,0x2dc,0x2122,0x161,0x203a,0x153,0,0x17e,0x178};
    if(encoding_==1252){const uint32_t cp=b>=128&&b<160?cp1252[b-128]:b;if(!xmlCodepoint(cp))return false;utf8(out,cp);return true;}
    if(left_){if((b&0xc0)!=0x80)return false;cp_=(cp_<<6)|(b&63);if(--left_)return true;if(cp_<minimum_||!xmlCodepoint(cp_))return false;utf8(out,cp_);return true;}
    if(b<128){if(!xmlCodepoint(b))return false;out+=char(b);return true;}
    if(b>=0xc2&&b<=0xdf){left_=1;cp_=b&31;minimum_=128;}
    else if(b>=0xe0&&b<=0xef){left_=2;cp_=b&15;minimum_=2048;}
    else if(b>=0xf0&&b<=0xf4){left_=3;cp_=b&7;minimum_=65536;}
    else return false;
    return true;
  }
  bool complete()const{return left_==0;}
 private:
  uint32_t encoding_,cp_=0,minimum_=0;unsigned left_=0;
};

struct MobiChapter {uint32_t offset=0,label=0;std::string title;};
// Bounded compiled-NCX reader. Format facts were checked against independent
// readers/writers; no third-party implementation is linked or copied here.
class MobiIndex {
 public:
  MobiIndex(IReadFile& file,const std::vector<uint32_t>& positions):file_(file),positions_(positions){}
  EngineStatus read(uint32_t index,uint32_t textRecords,uint32_t textBytes){
    if(index==0||index==UINT32_MAX)return EngineStatus::Ready;
    if(index<=textRecords)return EngineStatus::InvalidBook;
    std::vector<uint8_t> data;
    if(!record(index,data))return status_;
    if(!header(data)||be32(data.data()+16)!=2)return EngineStatus::InvalidBook;
    const uint32_t parts=be32(data.data()+24),encoding=be32(data.data()+28),expected=be32(data.data()+36),strings=be32(data.data()+52);
    if(encoding!=65001&&encoding!=1252)return EngineStatus::UnsupportedFormat;
    if(!parts||parts>32||!strings||strings>8||!expected||expected>512||uint64_t(index)+parts+strings+1>=positions_.size())return EngineStatus::InvalidBook;
    const uint32_t tagAt=be32(data.data()+180),headerSize=be32(data.data()+4);
    if(tagAt<headerSize||tagAt>data.size()||data.size()-tagAt<12||std::memcmp(data.data()+tagAt,"TAGX",4))return EngineStatus::InvalidBook;
    const uint32_t tagBytes=be32(data.data()+tagAt+4),controls=be32(data.data()+tagAt+8);
    if(tagBytes<12||tagBytes>data.size()-tagAt||(tagBytes-12)%4||tagBytes>268||!controls||controls>8)return EngineStatus::InvalidBook;
    struct Tag{uint8_t id,arity,mask,control;};std::vector<Tag> tags;uint32_t control=0;uint8_t used=0;std::set<uint8_t> ids;
    for(uint32_t at=tagAt+12;at<tagAt+tagBytes;at+=4){const auto* p=data.data()+at;
      if(p[3]){if(p[3]!=1||p[0]||p[1]||p[2]||control>=controls)return EngineStatus::InvalidBook;++control;used=0;continue;}
      if(control>=controls||!p[0]||!p[1]||p[1]>16||!p[2]||(used&p[2])||!ids.insert(p[0]).second)return EngineStatus::InvalidBook;
      used|=p[2];uint32_t mask=p[2];while(!(mask&1))mask>>=1;
      if(mask&(mask+1))return EngineStatus::InvalidBook; // counts require contiguous mask bits
      tags.push_back({p[0],p[1],p[2],static_cast<uint8_t>(control)});
    }
    if(control!=controls||!ids.count(1)||!ids.count(3))return EngineStatus::InvalidBook;
    for(uint32_t part=0;part<parts;++part){
      if(!record(index+1+part,data))return status_;
      if(!header(data)||be32(data.data()+16)!=0)return EngineStatus::InvalidBook;
      const uint32_t end=be32(data.data()+20),count=be32(data.data()+24),start=be32(data.data()+4);
      if(!count||count>expected-chapters.size()||end<start||end>data.size()||data.size()-end<4||std::memcmp(data.data()+end,"IDXT",4)||count>(data.size()-end-4)/2)return EngineStatus::InvalidBook;
      for(uint32_t n=0;n<count;++n){
        std::size_t at=be16(data.data()+end+4+2*n);const std::size_t limit=n+1<count?be16(data.data()+end+6+2*n):end;
        if(at<start||at>=limit||limit>end)return EngineStatus::InvalidBook;
        const auto keyBytes=data[at++];if(!keyBytes||keyBytes>limit-at)return EngineStatus::InvalidBook;at+=keyBytes;
        if(controls>limit-at)return EngineStatus::InvalidBook;const auto controlAt=at;at+=controls;
        struct Field{Tag tag;uint32_t count,bytes;};std::vector<Field> fields;
        std::array<uint8_t,8> known{};
        for(const auto& t:tags){known[t.control]|=t.mask;uint32_t value=data[controlAt+t.control]&t.mask;if(!value)continue;
          uint32_t bytes=0;
          if(value==t.mask&&(t.mask&(t.mask-1))){if(!integer(data,at,limit,bytes)||bytes>limit-at)return EngineStatus::InvalidBook;value=0;}
          else{uint32_t mask=t.mask;while(!(mask&1)){mask>>=1;value>>=1;}value*=t.arity;}
          fields.push_back({t,value,bytes});
        }
        for(uint32_t i=0;i<controls;++i)if(data[controlAt+i]&uint8_t(~known[i]))return EngineStatus::InvalidBook;
        MobiChapter chapter;bool positionSeen=false,labelSeen=false;uint32_t chapterBytes=0;
        for(const auto& f:fields){
          if(f.bytes>limit-at)return EngineStatus::InvalidBook;
          const auto valueEnd=f.bytes?at+f.bytes:limit;uint32_t values=0;
          while(f.bytes?at<valueEnd:values<f.count){uint32_t value=0;if(++values>256||!integer(data,at,valueEnd,value))return EngineStatus::InvalidBook;
            if(f.tag.id==1){if(positionSeen)return EngineStatus::InvalidBook;positionSeen=true;chapter.offset=value;}
            if(f.tag.id==3){if(labelSeen)return EngineStatus::InvalidBook;labelSeen=true;chapter.label=value;}
            if(f.tag.id==2){if(chapterBytes||!value)return EngineStatus::InvalidBook;chapterBytes=value;}
          }
          if(f.bytes&&values%f.tag.arity)return EngineStatus::InvalidBook;
        }
        while(at<limit)if(data[at++])return EngineStatus::InvalidBook;
        if(!positionSeen||!labelSeen||chapter.offset>=textBytes||chapterBytes>textBytes-chapter.offset)return EngineStatus::InvalidBook;
        chapters.push_back(std::move(chapter));
      }
    }
    if(chapters.size()!=expected)return EngineStatus::InvalidBook;
    // Scan string records so a label cannot point into the middle of a UTF-8
    // string or a length prefix. Retain only actually referenced labels.
    std::set<uint32_t> wanted;for(const auto& c:chapters)wanted.insert(c.label);
    std::size_t titleBytes=0;
    for(uint32_t part=0;part<strings;++part){
      if(!record(index+1+parts+part,data))return status_;
      std::size_t at=0;
      while(at<data.size()){
        if(data[at]==0&&std::all_of(data.begin()+at,data.end(),[](uint8_t b){return b==0;}))break;
        const auto label=part*65536+static_cast<uint32_t>(at);uint32_t length=0;
        if(!integer(data,at,data.size(),length)||!length||length>data.size()-at)return EngineStatus::InvalidBook;
        if(wanted.count(label)){
          if(length>1024)return EngineStatus::OutOfMemory;
          std::string title;TextDecoder decoder(encoding);
          for(uint32_t i=0;i<length;++i)if(!decoder.push(data[at+i],title))return EngineStatus::InvalidBook;
          if(!decoder.complete()||std::all_of(title.begin(),title.end(),white))return EngineStatus::InvalidBook;
          for(auto& c:chapters)if(c.label==label){if(titleBytes+title.size()>128*1024)return EngineStatus::OutOfMemory;titleBytes+=title.size();c.title=title;}wanted.erase(label);
        }
        at+=length;
      }
    }
    return wanted.empty()?EngineStatus::Ready:EngineStatus::InvalidBook;
  }
  std::vector<MobiChapter> chapters;
 private:
  static bool header(const std::vector<uint8_t>& b){return b.size()>=192&&!std::memcmp(b.data(),"INDX",4)&&be32(b.data()+4)>=192&&be32(b.data()+4)<=b.size();}
  static bool integer(const std::vector<uint8_t>& b,std::size_t& at,std::size_t end,uint32_t& value){
    value=0;for(unsigned n=0;n<5&&at<end;++n){const auto c=b[at++];if(value>(UINT32_MAX-(c&127))/128)return false;value=value*128+(c&127);if(c&128)return true;}return false;
  }
  bool record(uint32_t index,std::vector<uint8_t>& out){
    if(uint64_t(index)+1>=positions_.size()){status_=EngineStatus::InvalidBook;return false;}
    const auto bytes=positions_[index+1]-positions_[index];if(bytes>65536){status_=EngineStatus::OutOfMemory;return false;}
    out.resize(bytes);if(!readExact(file_,positions_[index],out.data(),bytes)){status_=EngineStatus::StorageError;return false;}return true;
  }
  IReadFile& file_;const std::vector<uint32_t>& positions_;EngineStatus status_=EngineStatus::Ready;
};

// ── 纯 KF8（.azw3）支撑 ──────────────────────────────────────────────────
// KF8 的正文记录**不是**线性 HTML：它被切成"骨架（skeleton）+ 片段（fragment）"，
// 骨架里留插入点，片段按索引插回去才是完整的 xhtml。这里对齐 KindleUnpack 的
// mobi_k8proc：FDST 给出流表，SKEL 给出每个骨架的位置/长度/片段数，FRAG 给出
// 每个片段的插入位置与长度。插入位置是**已插入片段之后的坐标**（即装配缓冲里的
// 下标），所以必须边插边读，不能按原始骨架偏移算。
//
// 只取 flow 0（正文）。样式流（CSS/SVG）一律降级 —— 与 MOBI7 现有的
// "复杂样式未保留"口径一致；固定版式（漫画）不在支持范围。
constexpr std::size_t kK8MaxPartBytes = 4 * 1024 * 1024;   // 单节装配上限（实测最大 188 KB）

struct K8Skeleton {std::string name;uint32_t fragCount=0,pos=0,len=0;};
struct K8Fragment {uint32_t insertPos=0,length=0;};

// MOBI 的变长整数：高位置 1 表示还有下一字节，大端累积（与 MobiIndex 同一套）。
bool k8Integer(const std::vector<uint8_t>& b,std::size_t& at,std::size_t end,uint32_t& value){
  value=0;
  for(unsigned n=0;n<5&&at<end;++n){const auto c=b[at++];if(value>(UINT32_MAX-(c&127))/128)return false;value=value*128+(c&127);if(c&128)return true;}
  return false;
}

// INDX/TAGX/IDXT 的通用读取（KF8 的 SKEL/FRAG 两套索引用同一套解码）。
// 只保留正文需要的四个 tag：1/3/4/6。
class K8Index {
 public:
  struct Entry {std::string key;std::vector<uint32_t> tag1,tag3,tag4,tag6;};
  K8Index(IReadFile& file,const std::vector<uint32_t>& offsets):file_(file),offsets_(offsets){}
  bool read(uint32_t index,std::vector<Entry>& out,std::string& why){
    out.clear();
    std::vector<uint8_t> main;
    if(!record(index,main)||main.size()<192||std::memcmp(main.data(),"INDX",4)){why="KF8 索引缺少 INDX 头";return false;}
    const uint32_t parts=be32(main.data()+24);
    if(!parts||parts>64){why="KF8 索引分区数无效";return false;}
    const uint32_t tagAt=be32(main.data()+180);
    if(tagAt<192||std::size_t(tagAt)+12>main.size()||std::memcmp(main.data()+tagAt,"TAGX",4)){why="KF8 索引缺少 TAGX";return false;}
    const uint32_t tagBytes=be32(main.data()+tagAt+4),controls=be32(main.data()+tagAt+8);
    if(tagBytes<12||tagBytes>main.size()-tagAt||(tagBytes-12)%4||!controls||controls>4){why="KF8 TAGX 长度无效";return false;}
    std::vector<Tag> tags;uint8_t control=0;
    for(uint32_t at=tagAt+12;at<tagAt+tagBytes;at+=4){
      const uint8_t* p=main.data()+at;
      if(p[3]){++control;continue;}
      tags.push_back({p[0],p[1],p[2],control});
    }
    for(uint32_t part=0;part<parts;++part){
      std::vector<uint8_t> d;
      if(!record(index+1+part,d)||d.size()<192||std::memcmp(d.data(),"INDX",4)){why="KF8 索引分区缺失";return false;}
      const uint32_t idxt=be32(d.data()+20),count=be32(d.data()+24);
      if(!count||idxt+4>d.size()||std::memcmp(d.data()+idxt,"IDXT",4)){why="KF8 索引 IDXT 无效";return false;}
      if(count>65535||std::size_t(idxt)+4+2ull*count>d.size()){why="KF8 索引偏移表越界";return false;}
      for(uint32_t n=0;n<count;++n){
        std::size_t at=be16(d.data()+idxt+4+2*n);
        const std::size_t limit=n+1<count?be16(d.data()+idxt+6+2*n):idxt;
        if(at>=limit||limit>d.size()){why="KF8 索引条目越界";return false;}
        Entry entry;
        const auto keyBytes=d[at++];
        if(!keyBytes||at+keyBytes+controls>limit){why="KF8 索引键无效";return false;}
        entry.key.assign(reinterpret_cast<const char*>(d.data()+at),keyBytes);
        at+=keyBytes;
        if(!mapped(d,at,limit,controls,tags,entry,why))return false;
        out.push_back(std::move(entry));
      }
    }
    if(out.size()>65535){why="KF8 索引条目过多";return false;}
    return true;
  }
 private:
  struct Tag{uint8_t id,arity,mask,control;};
  bool record(uint32_t index,std::vector<uint8_t>& out){
    if(uint64_t(index)+1>=offsets_.size())return false;
    const auto bytes=offsets_[index+1]-offsets_[index];
    if(bytes>65536)return false;
    out.resize(bytes);
    return readExact(file_,offsets_[index],out.data(),bytes);
  }
  // 控制字节 → (tag, 值个数)。值为全 1 且掩码多于 1 位时，紧跟一个"字节长度"
  // 变长整数，随后是那一段值；否则值个数 = 字段值 × arity。
  // ⚠️ "字节长度"字段先于所有值，且按 tag 顺序排列 —— 两段不能混用一个游标。
  static bool mapped(const std::vector<uint8_t>& d,std::size_t at,std::size_t limit,uint32_t controls,
                     const std::vector<Tag>& tags,Entry& entry,std::string& why){
    if(controls>limit-at){why="KF8 控制字节越界";return false;}
    const std::size_t controlAt=at;
    std::size_t valueAt=at+controls;
    struct Pending{uint8_t id;uint32_t count;uint32_t bytes;};
    std::vector<Pending> pending;
    for(const auto& t:tags){
      const uint32_t raw=d[controlAt+t.control]&t.mask;
      if(!raw)continue;
      if(raw==t.mask&&(t.mask&(t.mask-1))){
        uint32_t bytes=0;
        if(!k8Integer(d,valueAt,limit,bytes)){why="KF8 索引值长度无效";return false;}
        pending.push_back({t.id,0,bytes});
      }else{
        uint32_t mask=t.mask,value=raw;
        while(!(mask&1)){mask>>=1;value>>=1;}
        if(value*t.arity>64){why="KF8 索引值个数过多";return false;}
        pending.push_back({t.id,value*t.arity,0});
      }
    }
    std::vector<uint32_t> ignored;
    for(const auto& p:pending){
      std::vector<uint32_t>& sink=p.id==1?entry.tag1:p.id==3?entry.tag3:p.id==4?entry.tag4:p.id==6?entry.tag6:ignored;
      if(p.bytes){
        std::size_t consumed=0;
        while(consumed<p.bytes){
          const std::size_t before=valueAt;uint32_t v=0;
          if(!k8Integer(d,valueAt,limit,v)||valueAt==before){why="KF8 索引值截断";return false;}
          consumed+=valueAt-before;
          if(sink.size()<96)sink.push_back(v);
        }
      }else{
        for(uint32_t i=0;i<p.count;++i){
          uint32_t v=0;
          if(!k8Integer(d,valueAt,limit,v)){why="KF8 索引值截断";return false;}
          if(sink.size()<96)sink.push_back(v);
        }
      }
    }
    return true;
  }
  IReadFile& file_;const std::vector<uint32_t>& offsets_;
};

// ── HUFF/CDIC 解压（AZW3 常见的压缩方式，2026-12-10）──────────────────────
//
// 为什么会缺：亚马逊自家工具出的 AZW3 大量用 HUFF/CDIC，固件原来在压缩类型
// 那一行直接拒（用户那本《罪与罚》就是这种，日志 `MOBI Huff/CDIC压缩尚未支持`）。
// 算法照 Calibre `ebooks/mobi/huffcdic.py`（原注释致谢 darkninja / igorsk）：
//   · HUFF 记录 = 256 项「首字节 → 码长 / 是否终结 / 码区间」+ 32 组 min/max；
//   · CDIC 记录 = 短语表；解出来的码是**短语下标**，短语本身还是位流、还能
//     引用别的短语 ⇒ 按需展开 + 记忆化（首次用到才解，解过就缓存）。
// 内存：一本 1.3 MB 的书字典 100~400 KB，而开书瞬间内部堆只剩 ~139 KB
// （真机 2026-12-10：internal=139208 / largest=98292），所以 CDIC 原始字节、
// 短语数组与展开结果一律优先放 PSRAM，拿不到再退回内部堆。
struct HuffCdic {
  struct Entry { std::uint8_t codelen = 0, terminal = 0; std::uint32_t maxcode = 0; };
  // state：0 未展开 / 1 展开中（防环引用）/ 2 已展开；inArena 决定 at 落在哪块缓冲。
  struct Phrase { std::uint32_t at = 0; std::uint16_t len = 0; std::uint8_t state = 0, inArena = 0; };
  Entry dict1[256]{};
  std::uint32_t mincode[33]{}, maxcode[33]{};
  std::uint8_t* cdic = nullptr; std::size_t cdicCap = 0, cdicLen = 0;
  Phrase* phrases = nullptr; std::size_t phraseCount = 0, phraseCap = 0;
  std::uint8_t* arena = nullptr; std::size_t arenaLen = 0, arenaCap = 0;
  HuffCdic() = default;
  HuffCdic(const HuffCdic&) = delete;
  HuffCdic& operator=(const HuffCdic&) = delete;
  ~HuffCdic() {
    bigFree(cdic);
    bigFree(arena);
    bigFree(phrases);
  }
  static void* bigAlloc(std::size_t bytes) { return NormBigAlloc(bytes); }
  static void bigFree(void* p) { NormBigFree(p); }
  // 扩容必须"新分配 + 拷贝 + 释放"：内部堆与 PSRAM 之间没有 realloc 语义。
  void* bigGrow(void* p, std::size_t oldBytes, std::size_t bytes) {
    void* q = nullptr;
    NormBigGrowCopy(p, oldBytes, bytes, &q);
    return q;
  }
  bool reserveCdic(std::size_t bytes) {
    if (cdicLen + bytes <= cdicCap) return true;
    std::size_t cap = cdicCap ? cdicCap : 65536;
    while (cap < cdicLen + bytes) cap *= 2;
    auto* p = static_cast<std::uint8_t*>(bigGrow(cdic, cdicLen, cap));
    if (!p) return false;
    cdic = p; cdicCap = cap;
    return true;
  }
  bool reservePhrases(std::size_t count) {
    if (count <= phraseCap) return true;
    std::size_t cap = phraseCap ? phraseCap : 4096;
    while (cap < count) cap *= 2;
    auto* p = static_cast<Phrase*>(bigGrow(phrases, phraseCap * sizeof(Phrase), cap * sizeof(Phrase)));
    if (!p) return false;
    phrases = p; phraseCap = cap;
    return true;
  }
  bool arenaAppend(const std::uint8_t* p, std::size_t n) {
    if (arenaLen + n > 8u * 1024u * 1024u) return false;   // 字典膨胀上限，防坏文件吃光内存
    if (arenaLen + n > arenaCap) {
      std::size_t cap = arenaCap ? arenaCap : 65536;
      while (cap < arenaLen + n) cap *= 2;
      auto* q = static_cast<std::uint8_t*>(bigGrow(arena, arenaLen, cap));
      if (!q) return false;
      arena = q; arenaCap = cap;
    }
    std::memcpy(arena + arenaLen, p, n);
    arenaLen += n;
    return true;
  }
  bool loadHuff(const std::uint8_t* p, std::size_t n) {
    if (n < 16 || std::memcmp(p, "HUFF", 4) != 0) return false;
    const std::uint32_t off1 = be32(p + 8), off2 = be32(p + 12);
    if (std::size_t(off1) + 1024 > n || std::size_t(off2) + 256 > n) return false;
    for (unsigned i = 0; i < 256; ++i) {
      const std::uint32_t v = be32(p + off1 + 4 * i);
      const unsigned codelen = v & 0x1F;
      if (codelen == 0 || codelen > 32) return false;
      dict1[i].codelen = static_cast<std::uint8_t>(codelen);
      dict1[i].terminal = (v & 0x80) ? 1 : 0;
      // 码区间归一化到 32 位高位对齐：r = (maxcode - code) >> (32 - codelen)。
      dict1[i].maxcode = ((static_cast<std::uint32_t>(v >> 8) + 1u) << (32 - codelen)) - 1u;
    }
    mincode[0] = maxcode[0] = 0;
    for (unsigned cl = 1; cl <= 32; ++cl) {
      const std::uint32_t lo = be32(p + off2 + 4 * (2 * (cl - 1)));
      const std::uint32_t hi = be32(p + off2 + 4 * (2 * (cl - 1) + 1));
      mincode[cl] = cl >= 32 ? lo : lo << (32 - cl);
      maxcode[cl] = cl >= 32 ? hi : ((hi + 1u) << (32 - cl)) - 1u;
    }
    return true;
  }
  // base 指向**已拷贝进 cdic 缓冲**的 CDIC 记录起点。
  // `baseOffset` = 这条 CDIC 记录在 cdic 缓冲里的起点（第二条起的偏移必须带上它，
  // 否则短语指针会指到前一条记录里去，解出来是乱码 ⇒ "MOBI正文编码损坏"）。
  bool loadCdicAt(const std::uint8_t* base, std::size_t n, std::size_t baseOffset) {
    if (n < 16 || std::memcmp(base, "CDIC", 4) != 0) return false;
    const std::uint32_t declared = be32(base + 8), bits = be32(base + 12);
    if (bits == 0 || bits > 16) return false;
    const std::size_t available = declared > phraseCount ? declared - phraseCount : 0;
    const std::size_t tableCount = std::min<std::size_t>(std::size_t(1) << bits, available);
    if (!tableCount || !reservePhrases(phraseCount + tableCount)) return false;
    for (std::size_t i = 0; i < tableCount; ++i) {
      const std::uint16_t off = be16(base + 16 + 2 * i);
      if (std::size_t(off) + 2 > n) return false;
      const std::uint16_t head = be16(base + 16 + off);
      const std::size_t len = head & 0x7FFF;
      if (std::size_t(off) + 2 + len > n) return false;
      Phrase& phrase = phrases[phraseCount++];
      // at 一律记**相对各自缓冲**的偏移：写进状态的是"这块数据在哪"。
      phrase.at = static_cast<std::uint32_t>(baseOffset + std::size_t(off) + 18);
      phrase.len = static_cast<std::uint16_t>(len);
      phrase.state = (head & 0x8000) ? 2 : 0;   // 高位置 1 = 已经是明文，不用再解
      phrase.inArena = 0;
    }
    return true;
  }
  bool loadFrom(IReadFile& f, const std::vector<std::uint32_t>& offsets,
                std::uint32_t first, std::uint32_t count) {
    if (!count || std::size_t(first) + count >= offsets.size()) return false;
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::uint32_t bytes = offsets[first + i + 1] - offsets[first + i];
      if (!bytes || bytes > 65536) return false;
      if (i == 0) {
        std::vector<std::uint8_t> buf(bytes);
        if (!readExact(f, offsets[first], buf.data(), bytes)) return false;
        if (!loadHuff(buf.data(), bytes)) return false;
        continue;
      }
      if (!reserveCdic(bytes)) return false;
      const std::size_t baseOff = cdicLen;
      if (!readExact(f, offsets[first + i], cdic + cdicLen, bytes)) return false;
      const auto* base = cdic + cdicLen;
      cdicLen += bytes;
      if (!loadCdicAt(base, bytes, baseOff)) return false;
    }
    return true;
  }
  // sink 只提供 append(const uint8_t*, size_t)；记录解码与短语展开共用这一套位流逻辑。
  template <class Sink>
  bool decodeStream(const std::uint8_t* data, std::size_t size, Sink& sink, unsigned depth) {
    std::int64_t bitsLeft = static_cast<std::int64_t>(size) * 8;
    std::size_t pos = 0;
    std::uint64_t window = 0;
    int n = 32;
    const auto reload = [&] {
      window = 0;
      for (std::size_t i = 0; i < 8; ++i) window = (window << 8) | (pos + i < size ? data[pos + i] : 0u);
    };
    reload();
    for (;;) {
      if (n <= 0) { pos += 4; reload(); n += 32; }
      const std::uint32_t code = static_cast<std::uint32_t>(window >> n);
      unsigned codelen = dict1[code >> 24].codelen;
      if (!codelen) return false;
      std::uint32_t bound = dict1[code >> 24].maxcode;
      if (!dict1[code >> 24].terminal) {
        while (code < mincode[codelen]) { if (++codelen > 32) return false; }
        bound = maxcode[codelen];
      }
      n -= static_cast<int>(codelen);
      bitsLeft -= static_cast<std::int64_t>(codelen);
      if (bitsLeft < 0) break;   // 尾部填充位：解到这里就停，与 Calibre 一致
      const std::uint32_t index = (bound - code) >> (32 - codelen);
      if (index >= phraseCount) return false;
      Phrase& phrase = phrases[index];
      if (phrase.state == 0 && !expandPhrase(index, depth)) return false;
      if (phrase.state != 2) return false;
      sink.append(phrase.inArena ? arena + phrase.at : cdic + phrase.at, phrase.len);
    }
    return true;
  }
  bool expandPhrase(std::uint32_t index, unsigned depth) {
    if (depth >= 8) return false;   // 嵌套层数保护：真书不超过 3 层
    Phrase& phrase = phrases[index];
    if (phrase.state == 2) return true;
    if (phrase.state == 1) return false;   // 循环引用 = 坏文件
    phrase.state = 1;
    if (phrase.inArena) { phrase.state = 2; return true; }
    // ⚠️ 必须用**独立暂存**：把本短语直接写进 arena 的话，展开过程中遇到的嵌套短语
    // 会追加到 arena 末尾 —— 也就是插进本短语输出的中间，解出来就是乱码
    // （2026-12-10 真机前实测：《罪与罚》第 126 字节处开始多出 "http://www.w3.org/"）。
    struct ScratchSink {
      std::vector<std::uint8_t>& out;
      void append(const std::uint8_t* p, std::size_t n) { out.insert(out.end(), p, p + n); }
    };
    std::vector<std::uint8_t> scratch;
    scratch.reserve(static_cast<std::size_t>(phrase.len) * 4 + 64);
    ScratchSink sink{scratch};
    const std::uint8_t* raw = cdic + phrase.at;
    const std::size_t rawLen = phrase.len;
    if (!decodeStream(raw, rawLen, sink, depth + 1)) { phrase.state = 0; return false; }
    if (!scratch.empty() && scratch.size() <= 0xFFFF) {
      const std::size_t start = arenaLen;
      if (arenaAppend(scratch.data(), scratch.size())) {
        phrase.at = static_cast<std::uint32_t>(start);
        phrase.len = static_cast<std::uint16_t>(scratch.size());
        phrase.inArena = 1;
        phrase.state = 2;
        return true;
      }
    }
    phrase.state = 0;
    return false;
  }
  bool unpackRecord(const std::uint8_t* data, std::size_t size, std::vector<std::uint8_t>& out) {
    struct VectorSink {
      std::vector<std::uint8_t>& out;
      void append(const std::uint8_t* p, std::size_t n) { out.insert(out.end(), p, p + n); }
    } sink{out};
    out.clear();
    if (!decodeStream(data, size, sink, 0)) return false;
    return out.size() <= 65536;
  }
};

// 记录解压的两个工具在下面才定义（PalmDOC），这里先声明。
bool trimExtras(const std::vector<uint8_t>& record,uint16_t flags,std::size_t& size);
bool unpack(const std::vector<uint8_t>& in,std::size_t size,uint16_t compression,uint16_t cap,
            std::vector<uint8_t>& out,HuffCdic* huff);


// 顺序读 rawML：KF8 的访问位置严格递增（骨架 → 它的片段 → 下一个骨架），
// 所以不建偏移表，跨过的记录解压完就丢。
class K8Text {
 public:
  K8Text(IReadFile& file,const std::vector<uint32_t>& offsets,uint16_t textCount,
         uint16_t compression,uint16_t recordSize,uint16_t extras,HuffCdic* huff)
      :file_(file),offsets_(offsets),textCount_(textCount),compression_(compression),
       recordSize_(recordSize),extras_(extras),huff_(huff){}
  bool readAt(uint64_t offset,uint8_t* out,uint32_t length){
    while(length){
      if(!ensure(offset))return false;
      const uint32_t available=static_cast<uint32_t>(bufEnd_-offset);
      if(!available)return false;
      const uint32_t take=std::min(length,available);
      std::memcpy(out,plain_.data()+std::size_t(offset-bufStart_),take);
      out+=take;offset+=take;length-=take;
    }
    return true;
  }
 private:
  bool ensure(uint64_t offset){
    if(offset>=bufStart_&&offset<bufEnd_)return true;
    while(nextRecord_<=textCount_){
      const uint32_t bytes=offsets_[nextRecord_+1]-offsets_[nextRecord_];
      if(bytes>65536)return false;
      record_.resize(bytes);
      if(!readExact(file_,offsets_[nextRecord_],record_.data(),bytes))return false;
      std::size_t size=0;
      if(!trimExtras(record_,extras_,size)||!unpack(record_,size,compression_,recordSize_,plain_,huff_))return false;
      bufStart_=decoded_;bufEnd_=decoded_+plain_.size();++nextRecord_;decoded_=bufEnd_;
      if(offset>=bufStart_&&offset<bufEnd_)return true;
    }
    return false;
  }
  IReadFile& file_;const std::vector<uint32_t>& offsets_;
  uint16_t textCount_,compression_,recordSize_,extras_;HuffCdic* huff_;
  std::vector<uint8_t> record_,plain_;
  std::size_t nextRecord_=1;uint64_t bufStart_=0,bufEnd_=0,decoded_=0;
};

// 一个骨架 → 一段完整 xhtml。片段按 FRAG 表顺序插进**装配缓冲**（下标即插入位置，
// 已经包含前面插进来的片段）；越界位置一律夹到末尾，与 KindleUnpack 的行为一致。
bool assembleK8Part(K8Text& text,const K8Skeleton& skel,const std::vector<K8Fragment>& frags,
                    std::size_t& fragAt,std::vector<uint8_t>& part,std::string& why){
  part.clear();
  if(!skel.len||skel.len>kK8MaxPartBytes){why="KF8 骨架长度无效";return false;}
  part.resize(skel.len);
  if(!text.readAt(skel.pos,part.data(),skel.len)){why="KF8 骨架读取失败";return false;}
  uint64_t base=uint64_t(skel.pos)+skel.len;
  std::vector<uint8_t> frag;
  for(uint32_t i=0;i<skel.fragCount;++i){
    if(fragAt>=frags.size()){why="KF8 片段表条数不足";return false;}
    const auto& f=frags[fragAt++];
    if(!f.length||f.length>kK8MaxPartBytes){why="KF8 片段长度无效";return false;}
    frag.resize(f.length);
    if(!text.readAt(base,frag.data(),f.length)){why="KF8 片段读取失败";return false;}
    base+=f.length;
    std::size_t at=part.size();
    if(f.insertPos>=skel.pos)at=std::size_t(std::min<uint64_t>(uint64_t(f.insertPos)-skel.pos,part.size()));
    part.insert(part.begin()+at,frag.begin(),frag.end());
    if(part.size()>kK8MaxPartBytes){why="KF8 单节装配超过上限";return false;}
  }
  return true;
}

// 从装配好的一节里取 <title>（KF8 的章名就在这里；取不到由调用方兜底）。
// 从装配好的一节里取章名。
//
// ⚠️ 顺序必须是 **h1..h6 优先、<title> 兜底**（与 MOBI7 的 scanChapters 同源）：
// KF8 的 <title> 常常不是章名，而是宣传语或整本书名（例：《瓦尔登湖》： 人与自然
// 和美共存的赞歌）。页脚只有一行、右边还有进度，长标题会直接压到进度数字上
// （2026-11-09 用户报"章节名称很长，重叠到右侧进度"）。
std::string k8PartTitle(const std::vector<uint8_t>& part){
  const std::string text(part.begin(),part.end());
  auto lower=[](std::string s){for(char& c:s)if(c>='A'&&c<='Z')c=char(c+32);return s;};
  const std::string low=lower(text);
  auto clean=[](const std::string& raw){
    std::string out;
    bool inTag=false;
    for(char c:raw){
      if(c=='<'){inTag=true;continue;}      // 标题里常嵌 <span>/<a>，取纯文本
      if(c=='>'){inTag=false;continue;}
      if(inTag)continue;
      if(c!='\t'&&c!='\r'&&c!='\n')out+=c;
    }
    while(!out.empty()&&out.front()==' ')out.erase(out.begin());
    while(!out.empty()&&out.back()==' ')out.pop_back();
    // 页脚可用宽度约 400px（21px 字号）⇒ 中文 16 字以内一定放得下。
    // 这里按 UTF-8 字符数截，不按字节，免得切出半个汉字。
    std::size_t chars=0,cut=out.size();
    for(std::size_t i=0;i<out.size();){
      const unsigned char c=static_cast<unsigned char>(out[i]);
      const std::size_t step=c<0x80?1:(c>>5)==0x6?2:(c>>4)==0xe?3:(c>>3)==0x1e?4:1;
      ++chars;
      if(chars==16){cut=i+step;break;}
      i+=step;
    }
    if(cut<out.size())out=out.substr(0,cut)+"..";
    return out;
  };
  // 这类书里 `<h*>` 有时被排版成页码（形如 `/十七/`），那不是章名 —— 跳过，
  // 否则目录会变成一串页码。
  const auto pageMarker=[](const std::string& s){
    if(s.size()<2)return true;
    if(s.front()=='/'&&s.back()=='/')return true;
    bool digits=true;
    for(char c:s)if(c<'0'||c>'9'){digits=false;break;}
    return digits;
  };
  std::size_t from=0;
  while(true){
    const auto at=low.find("<h",from);
    if(at==std::string::npos)break;
    if(at+2<low.size()&&low[at+2]>='1'&&low[at+2]<='6'&&
       (at+3==low.size()||low[at+3]=='>'||low[at+3]==' '||low[at+3]=='\n'||low[at+3]=='\r')){
      const auto gt=low.find('>',at);
      const auto close=gt==std::string::npos?std::string::npos:low.find("</h",gt);
      if(gt!=std::string::npos&&close!=std::string::npos){
        const auto name=clean(text.substr(gt+1,close-(gt+1)));
        if(!name.empty()&&!pageMarker(name))return name;
      }
    }
    from=at+2;
  }
  // h 元素一个都没有（目录页、版权页之类）：退回 <title>。
  const auto begin=low.find("<title>");
  if(begin!=std::string::npos){
    const auto end=low.find("</title>",begin);
    if(end!=std::string::npos){
      const auto name=clean(text.substr(begin+7,end-(begin+7)));
      // "未知" 是 kindlegen 给无名小节写的占位。
      if(!name.empty()&&name!="未知")return name;
    }
  }
  return {};
}

bool readMobiRecord(IReadFile& f,const std::vector<uint32_t>& offsets,uint32_t index,std::vector<uint8_t>& out){
  if(uint64_t(index)+1>=offsets.size())return false;
  const auto bytes=offsets[index+1]-offsets[index];
  if(bytes>65536)return false;
  out.resize(bytes);
  return readExact(f,offsets[index],out.data(),bytes);
}

uint32_t decimalKey(const std::string& key,uint32_t fallback){
  uint32_t value=0;
  if(key.empty()||key.size()>10)return fallback;
  for(char c:key){if(c<'0'||c>'9')return fallback;value=value*10+static_cast<uint32_t>(c-'0');}
  return value;
}

// 读 KF8 的三张表并做完整性校验：FDST（流表）、SKEL（骨架）、FRAG（片段）。
// `partBytes[i]` = 第 i 个骨架装配后的字节数，累加即正文流长度。
bool readKf8Tables(IReadFile& f,const std::vector<uint32_t>& offsets,uint32_t count,uint32_t header,
                   const std::vector<uint8_t>& r0,std::vector<K8Skeleton>& skels,
                   std::vector<K8Fragment>& frags,std::vector<uint32_t>& partBytes,
                   uint32_t& totalBytes,std::string& why){
  if(header<256){why="KF8 头长度不足";return false;}
  const uint32_t fdst=be32(r0.data()+192),skelIdx=be32(r0.data()+252),fragIdx=be32(r0.data()+248);
  if(!fdst||fdst>=count||!skelIdx||skelIdx>=count||!fragIdx||fragIdx>=count){why="缺少 FDST/SKEL/FRAG";return false;}
  std::vector<uint8_t> fd;
  if(!readMobiRecord(f,offsets,fdst,fd)){why="FDST 记录读取失败";return false;}
  if(fd.size()<12||std::memcmp(fd.data(),"FDST",4)){why="FDST 头无效";return false;}
  const uint32_t fdstHeader=be32(fd.data()+4),flows=be32(fd.data()+8);
  if(fdstHeader<12||!flows||flows>64||std::size_t(fdstHeader)+8ull*flows>fd.size()){why="FDST 表无效";return false;}
  if(be32(fd.data()+fdstHeader)!=0){why="FDST 正文流起点非 0";return false;}
  const uint32_t flowEnd=be32(fd.data()+fdstHeader+4);
  if(flowEnd<1024){why="正文流过短";return false;}
  K8Index sidx(f,offsets),fidx(f,offsets);
  std::vector<K8Index::Entry> se,fe;
  if(!sidx.read(skelIdx,se,why))return false;
  if(!fidx.read(fragIdx,fe,why))return false;
  if(se.empty()||fe.empty()){why="骨架或片段索引为空";return false;}
  skels.clear();skels.reserve(se.size());
  for(const auto& e:se){
    K8Skeleton s;s.name=e.key;
    s.fragCount=e.tag1.empty()?0:e.tag1[0];
    s.pos=e.tag6.size()>0?e.tag6[0]:0;
    s.len=e.tag6.size()>1?e.tag6[1]:0;
    skels.push_back(std::move(s));
  }
  frags.clear();frags.reserve(fe.size());
  for(const auto& e:fe){
    K8Fragment fr;
    fr.insertPos=decimalKey(e.key,UINT32_MAX);     // 片段键就是插入位置
    fr.length=e.tag6.size()>1?e.tag6[1]:0;
    frags.push_back(fr);
  }
  uint64_t acc=0;std::size_t fp=0;
  for(const auto& s:skels){
    if(!s.len||s.pos>=flowEnd||uint64_t(s.pos)+s.len>flowEnd){why="骨架越界";return false;}
    uint64_t bytes=s.len;
    for(uint32_t i=0;i<s.fragCount;++i){
      if(fp>=frags.size()){why="片段表条数不足";return false;}
      const auto& fr=frags[fp++];
      if(!fr.length||fr.insertPos==UINT32_MAX){why="片段条目无效";return false;}
      bytes+=fr.length;
      if(bytes>kK8MaxPartBytes){why="单节装配过大";return false;}
    }
    partBytes.push_back(static_cast<uint32_t>(bytes));
    acc+=bytes;
  }
  if(fp!=frags.size()){why="片段数与骨架声明不符";return false;}
  if(acc>flowEnd){why="骨架/片段与正文流不吻合";return false;}
  totalBytes=static_cast<uint32_t>(acc);
  return true;
}

// A text-first HTML reader, not a browser. It emits its own well-formed XHTML,
// keeps visible body text, block breaks and bounded inline emphasis, and never
// resolves URLs or executes markup. Images use generated record identifiers.
class HtmlText {
 public:
  // `skipImages`：这些 recindex（0 起算）对应的图片记录不可用（WebP/SVG、交错 GIF、损坏/超限）。
  // 遇到它们时**整条 `<img>` 都不输出**：留着会变成悬空引用，排版阶段直接报
  // "书籍结构或XML内容损坏"（2026-10-23 真机：rec126 是当时不支持的图，正文却引用了它）。
  HtmlText(ZipWriter& zip,
           const std::set<uint32_t>* skipImages=nullptr,uint32_t imageRecords=UINT32_MAX)
      :zip_(zip),skipImages_(skipImages),imageRecords_(imageRecords){}
  bool anchor(uint32_t offset){
    // Never insert markup inside a tag, entity or hidden head/style content.
    if(inTag_||!entity_.empty()||!skip_.empty())return false;
    pendingAnchors_.push_back(offset);return true;
  }
  bool push(char c){
    if(inTag_){
      tag_+=c;if(tag_.size()>8192)return false;
      if(tag_.size()>=3&&tag_.compare(0,3,"!--")==0){
        if(tag_.size()>=6&&tag_.compare(tag_.size()-3,3,"-->")==0){tag_.clear();inTag_=false;}return true;
      }
      if(quote_){if(c==quote_)quote_=0;return true;}
      if(c=='\"'||c=='\''){quote_=c;return true;}
      if(c!='>')return true;
      inTag_=false;const bool ok=tag();tag_.clear();return ok;
    }
    if(c=='<'){if(!entity_.empty()&&!literalEntity())return false;inTag_=true;return true;}
    if(!skip_.empty())return true;
    if(!entity_.empty()){
      if(c==';'){const bool ok=entity();entity_.clear();return ok;}
      if(entity_.size()<32&&((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='#')){entity_+=c;return true;}
      if(!literalEntity())return false;
    }
    if(c=='&'){entity_="&";return true;}
    return text(std::string(1,c));
  }
  bool finish(){
    if(inTag_||!skip_.empty()||(!entity_.empty()&&!literalEntity())||!pendingAnchors_.empty()||!visible_)return false;
    while(!inline_.empty())if(!closeInline(inline_.back()))return false;
    return flush();
  }
  bool ioFailed=false,unsupported=false;
  // 正文里确实引用了图片，但图片全被判为不可用（例如全书是 WebP/SVG 漫画）：
  // 这时 `finish()` 也会因没有可见内容而失败，调用方据此给出真正的原因。
  bool onlySkippedImages()const{return !visible_&&skippedImages_>0;}
  // 章首分页或装饰标签可能留下空节或待落锚点（缺陷 935）。
  // 等可见内容与锚点写入后再切，并确保标签和实体完整，避免拆出非法 XHTML。
  bool readyToSplit()const{return visible_&&pendingAnchors_.empty()&&!inTag_&&entity_.empty()&&skip_.empty()&&inline_.empty();}
  std::set<uint32_t> images;
  // 被丢掉的"画不出来的流图"张数（kindle:flow: / 内嵌 SVG），只进诊断串。
  uint32_t undrawable_=0;
 private:
  static bool attributes(const std::string& s,std::size_t i,std::map<std::string,std::string>& attrs){
    while(i<s.size()){
      while(i<s.size()&&white(s[i]))++i;
      if(i==s.size())return false;
      if(s[i]=='>')break;
      if(s[i]=='/'&&i+1<s.size()&&s[i+1]=='>')break;
      const auto begin=i;
      while(i<s.size()&&((s[i]>='a'&&s[i]<='z')||(s[i]>='0'&&s[i]<='9')||s[i]=='-'||s[i]=='_'||s[i]==':'))++i;
      if(i==begin||attrs.size()>=64)return false;const auto key=s.substr(begin,i-begin);
      while(i<s.size()&&white(s[i]))++i;std::string value;
      if(i<s.size()&&s[i]=='='){
        ++i;while(i<s.size()&&white(s[i]))++i;if(i==s.size())return false;
        if(s[i]=='\"'||s[i]=='\''){const char quote=s[i++];const auto at=i;while(i<s.size()&&s[i]!=quote)++i;if(i==s.size())return false;value=s.substr(at,i-at);++i;}
        else{const auto at=i;while(i<s.size()&&!white(s[i])&&s[i]!='>'&&s[i]!='/')++i;value=s.substr(at,i-at);}
      }
      if(!attrs.emplace(key,value).second)return false;
    }
    return true;
  }
  // 我们画不出来的 KF8 流图：`kindle:flow:<n>` 是 FDST 流（calibre 用来放装饰
  // SVG），`?mime=image/svg+xml` 是内嵌 SVG 资源。两者都没有可光栅化的位图。
  static bool undrawable(const std::string& src){
    static const std::string flow="kindle:flow:",embed="kindle:embed:";
    if(src.compare(0,flow.size(),flow)==0)return true;
    return src.compare(0,embed.size(),embed)==0&&src.find("mime=image/svg")!=std::string::npos;
  }
  bool imageTag(const std::string& s,std::size_t i){
    std::map<std::string,std::string> attrs;if(!attributes(s,i,attrs))return false;
    uint32_t reference=0;
    for(const char* key:{"hirecindex","recindex","lorecindex"}){const auto found=attrs.find(key);if(found==attrs.end())continue;
      uint32_t candidate=0;if(!number(found->second,candidate)||!candidate)return false;if(!reference)reference=candidate;}
    if(!reference){
      // KF8 的图片不是 recindex，而是 `<img src="kindle:embed:0001?mime=image/jpeg">`。
      // 编号是**32 进制、1 起算**（0-9 后接 a-v；kindlegen 写成大写，这里 tag 已被
      // 统一小写），与 recindex 指向同一批资源记录 —— 按 16 进制解会在 000i 上错位。
      const auto src=attrs.find("src");
      if(src!=attrs.end()){
        const std::string prefix="kindle:embed:";
        const auto& value=src->second;
        if(value.size()>prefix.size()&&value.compare(0,prefix.size(),prefix)==0){
          uint32_t n=0;
          for(std::size_t i=prefix.size();i<value.size()&&i<prefix.size()+8;++i){
            const char c=value[i];uint32_t digit=99;
            if(c>='0'&&c<='9')digit=uint32_t(c-'0');
            else if(c>='a'&&c<='v')digit=uint32_t(c-'a'+10);
            else break;
            n=n*32+digit;
          }
          if(n&&n<=4096)reference=n;
        }
        // 缺陷 951：一个 `<img src="kindle:flow:0004?mime=image/svg+xml">` 曾让整本
        // AZW3（MaxUndMoritz.azw3）判成"外部图片/媒体尚未支持"⇒ 整本打不开。
        // 这类图只丢这一张：不输出标签、不置 unsupported、也不算可见内容。
        // 真·外部地址（`http(s)://`、`file://`、相对文件名）仍维持整本不支持的策略。
        if(!reference&&undrawable(value)){++undrawable_;return true;}
      }
    }
    if(!reference){unsupported=true;return false;}
    if(reference>4096||(!images.count(reference-1)&&images.size()>=kMaxBodyImages))return false;
    if(reference>imageRecords_||(skipImages_&&skipImages_->count(reference-1))){++skippedImages_;return true;}   // 缺失/不可用的图连标签一起丢
    images.insert(reference-1);visible_=true;
    std::string size;for(const char* key:{"width","height"}){const auto a=attrs.find(key);uint32_t n=0;if(a!=attrs.end()&&number(a->second,n)&&n>0&&n<=4096)size+=" "+std::string(key)+"=\""+std::to_string(n)+"\"";}
    // 图前后的换行要丢掉：排版引擎把"整页只有一行空行"当成一页 ⇒ MOBI 漫画
    // 出现"一张图隔一张空白"（2026-11-23 实机；Calibre 里块的 display:block，
    // 不产生空行，所以看不到）。这里去掉图前面的换行，并让图后面的块边界也不留。
    dropPendingBreaks();
    if(!(anchors()&&marker(0)&&emit("<img src=\""+imageName(reference-1)+"\""+size+"/>")))return false;
    suppressBreaks_=true;
    return true;
  }
  bool closeInline(std::string name){
    auto found=std::find(inline_.rbegin(),inline_.rend(),name);
    if(found==inline_.rend())return true; // unmatched legacy HTML closing tag
    const auto keep=inline_.size()-1-static_cast<std::size_t>(found-inline_.rbegin());
    while(inline_.size()>keep){if(!emit("</"+inline_.back()+">"))return false;inline_.pop_back();}
    return true;
  }
  bool inlineTag(const std::string& name,bool closing,const std::string& source,std::size_t at){
    if(closing)return closeInline(name);
    // Leave room for wrapper and generated TOC anchors even in SMALL layout.
    if(inline_.size()>=(legacy_?12u:13u))return false;
    std::map<std::string,std::string> attrs;if(!attributes(source,at,attrs))return false;
    std::string style;
    const auto found=attrs.find("style");
    if(found!=attrs.end()){
      // Serialize only known emphasis properties. Never copy event handlers,
      // URLs, hiding rules or arbitrary markup from legacy HTML into XHTML.
      const auto decl=ParseBookInlineStyle(found->second.c_str());
      if(decl.weightBold>=0)style+=std::string("font-weight:")+(decl.weightBold?"bold;":"normal;");
      if(decl.styleItalic>=0)style+=std::string("font-style:")+(decl.styleItalic?"italic;":"normal;");
      if(decl.underline>=0)style+=std::string("text-decoration:")+(decl.underline?"underline;":"none;");
      if(!legacy_){
        if(decl.textIndentPct>=0){
          const auto fraction=decl.textIndentPct%100;
          style+="text-indent:"+std::to_string(decl.textIndentPct/100)+"."+(fraction<10?"0":"")+std::to_string(fraction)+"em;";
        }
        if(decl.align==InlineTextAlign::kCenter)style+="text-align:center;";
        if(decl.align==InlineTextAlign::kRight)style+="text-align:right;";
        if(decl.align==InlineTextAlign::kLeft)style+="text-align:left;";
      }
    }
    if(!emit("<"+name+(style.empty()?"":" style=\""+style+"\"")+">"))return false;
    inline_.push_back(name);
    auto end=source.find_last_not_of(" \t\r\n>");
    return end==std::string::npos||source[end]!='/'||closeInline(name);
  }
  bool flush(){if(out_.empty())return true;if(!zip_.write(out_)){ioFailed=true;return false;}out_.clear();return true;}
  bool emit(const std::string& s){out_+=s;return out_.size()<4096||flush();}
  bool text(const std::string& s){
    for(unsigned char c:s)if(c!=' '&&c!='\t'&&c!='\r'&&c!='\n'){
      visible_=true;suppressBreaks_=false;breaksSinceText_=0;
      if(!anchors())return false;break;}
    for(unsigned char c:s){
      if(!emit(escaped(std::string(1,static_cast<char>(c)))))return false;
      if((c&0xc0)!=0x80)utfRemaining_=c>=0xf0?3:c>=0xe0?2:c>=0xc0?1:0;
      else if(utfRemaining_)--utfRemaining_;
      if(markPending_&&!utfRemaining_&&c!=' '&&c!='\t'&&c!='\r'&&c!='\n')if(!marker(1))return false;
    }
    return true;
  }
  bool marker(uint8_t /*rewind*/){markPending_=false;return true;}
  bool anchors(){
    // Compiled targets often precede block/page-break markup. Place the anchor
    // at subsequent content, not on the previous decorative or blank page.
    // Preserve all whitespace/breaks and thus existing saved text positions.
    for(auto offset:pendingAnchors_)if(!emit("<span id=\"mobi-pos-"+std::to_string(offset)+"\"></span>"))return false;
    pendingAnchors_.clear();return true;
  }
  bool literalEntity(){const auto s=entity_;entity_.clear();return text(s);}
  bool entity(){
    const auto e=entity_.substr(1);
    struct Named{const char* name;uint32_t cp;};
    static constexpr Named names[]={{"amp",38},{"lt",60},{"gt",62},{"quot",34},{"apos",39},{"nbsp",160},{"mdash",0x2014},{"ndash",0x2013},{"hellip",0x2026},{"lsquo",0x2018},{"rsquo",0x2019},{"ldquo",0x201c},{"rdquo",0x201d},{"copy",169},{"reg",174}};
    uint32_t cp=0;for(const auto& n:names)if(e==n.name)cp=n.cp;
    if(e.size()>1&&e[0]=='#'){
      unsigned base=10;std::size_t i=1;if(e[i]=='x'||e[i]=='X'){base=16;++i;}if(i==e.size())return false;
      for(;i<e.size();++i){const char c=e[i];const unsigned d=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:99;
        if(d>=base||cp>(0x10ffff-d)/base)return false;cp=cp*base+d;}
      if(!xmlCodepoint(cp))return false;
    }
    if(!cp)return text(entity_+";"); // unknown named entity is visible, not discarded
    std::string s;utf8(s,cp);return text(s);
  }
  bool tag(){
    std::string s=tag_;for(char& c:s)if(c>='A'&&c<='Z')c=char(c+32);
    std::size_t i=0;while(i<s.size()&&(s[i]==' '||s[i]=='\t'||s[i]=='\n'||s[i]=='\r'))++i;
    bool closing=i<s.size()&&s[i]=='/';if(closing)++i;const auto begin=i;
    while(i<s.size()&&((s[i]>='a'&&s[i]<='z')||(s[i]>='0'&&s[i]<='9')||s[i]==':'))++i;
    const auto name=s.substr(begin,i-begin);
    if(!skip_.empty()){if(closing&&name==skip_)skip_.clear();return true;}
    if(name.empty())return false; // declarations/DTD are not accepted
    markPending_=true;
    if(name=="img"){if(closing)return true;return imageTag(s,i);}
    if(name=="script"||name=="iframe"||name=="object"||name=="svg"||name=="image"||name=="audio"||name=="video") {unsupported=true;return false;}
    if(!closing&&(name=="head"||name=="style")){skip_=name;return true;}
    if(name=="b"||name=="strong"||name=="i"||name=="em"||name=="u"||name=="span")return inlineTag(name,closing,s,i);
    if(!legacy_&&(name=="p"||name=="div"||name=="li"||name=="blockquote"||name=="ul"||name=="ol"||(name.size()==2&&name[0]=='h'&&name[1]>='1'&&name[1]<='6'))){
      // Optional HTML end tags: a new paragraph or sibling list item closes
      // the prior item, but not an outer item belonging to a nested list.
      if(!closing&&(name=="p"||name=="li")){
        for(auto it=inline_.rbegin();it!=inline_.rend();++it){
          if(*it=="ul"||*it=="ol")break;
          if(*it==name){if(!closeInline(name))return false;break;}
        }
      }
      return inlineTag(name,closing,s,i);
    }
    if(name=="p"||name=="div"||name=="br"||name=="li"||name=="tr"||name=="blockquote"||name=="mbp:pagebreak"||(name.size()==2&&name[0]=='h'&&name[1]>='1'&&name[1]<='6'))return blockBreak();
    if(name=="td"||name=="th")return text(" ");
    return true;
  }
  ZipWriter& zip_;bool legacy_=false;
  const std::set<uint32_t>* skipImages_=nullptr;uint32_t imageRecords_=UINT32_MAX;bool markPending_=true;unsigned utfRemaining_=0;uint32_t skippedImages_=0;
  // 块边界折叠成 <br/> 时用：`suppressBreaks_` = 刚输出过图片，紧跟的块边界不留空行；
  // `breaksSinceText_` = 距上一段文字已经压了几个换行（图片前要把它们撤掉）。
  bool suppressBreaks_=false;unsigned breaksSinceText_=0;
  bool blockBreak(){
    if(suppressBreaks_)return true;
    ++breaksSinceText_;
    return emit("<br/>");
  }
  // 撤掉 out_ 末尾的 "<br/>"。已经 flush 掉的撤不回（4096 一冲），概率很低且只影响
  // 一个空行，不额外做缓冲。
  void dropPendingBreaks(){
    static const std::string br="<br/>";
    while(breaksSinceText_>0&&out_.size()>=br.size()&&
          out_.compare(out_.size()-br.size(),br.size(),br)==0){
      out_.resize(out_.size()-br.size());--breaksSinceText_;
    }
    breaksSinceText_=0;
  }
  std::string tag_,entity_,skip_,out_;std::vector<std::string> inline_;std::vector<uint32_t> pendingAnchors_;char quote_=0;bool inTag_=false,visible_=false;
};

// Record-local PalmDOC back-references may overlap. Output is bounded by the
// declared record size; references cannot reach a previous record or underflow.
bool unpack(const std::vector<uint8_t>& in,std::size_t size,uint16_t compression,uint16_t cap,
            std::vector<uint8_t>& out,HuffCdic* huff){
  // HUFF/CDIC 走自己的位流解码器；cap 对它没有意义（解压后长度由码流决定），
  // 只由 unpackRecord 内部的 64 KiB 上限兜底。
  if(compression==17480)return huff&&huff->unpackRecord(in.data(),size,out);
  out.clear();
  for(std::size_t i=0;i<size;){
    uint8_t b=in[i++];
    if(compression==1||b==0||(b>=9&&b<128)){if(out.size()==cap)return false;out.push_back(b);}
    else if(b<=8){if(size-i<b||cap-out.size()<b)return false;out.insert(out.end(),in.begin()+i,in.begin()+i+b);i+=b;}
    else if(b<192){if(i==size)return false;const auto pair=uint16_t(uint16_t(b)<<8|in[i++]);const auto distance=(pair&0x3fff)>>3;const auto count=(pair&7)+3;
      if(!distance||std::size_t(distance)>out.size()||std::size_t(count)>cap-out.size())return false;
      for(int n=0;n<count;++n)out.push_back(out[out.size()-distance]);
    }else{if(cap-out.size()<2)return false;out.push_back(' ');out.push_back(b^128);}
  }
  return true;
}
bool trimExtras(const std::vector<uint8_t>& record,uint16_t flags,std::size_t& size){
  size=record.size();
  for(int bit=15;bit>=1;--bit)if(flags&(1u<<bit)){
    uint32_t length=0;unsigned used=0;bool end=false;
    while(used<4&&used<size){const auto b=record[size-1-used];length|=uint32_t(b&127)<<(7*used);++used;if(b&128){end=true;break;}}
    if(!end||length<used||length>size)return false;size-=length;
  }
  if(flags&1){if(!size)return false;const auto n=(record[size-1]&3)+1;if(std::size_t(n)>size)return false;size-=n;}
  return size!=0;
}

// 单条占位目录（Calibre / 纯图片书常见 "Table of Contents"）不是可用的章节结构，
// 不能让它成为整本书唯一的目录项。
bool isPlaceholderTocTitle(const std::string& raw){
  std::string t;
  for(unsigned char c:raw)if(c!=' '&&c!='\t'&&c!='\r'&&c!='\n')t+=static_cast<char>(c>='A'&&c<='Z'?c+32:c);
  if(t.empty())return true;
  return t=="contents"||t=="tableofcontents"||t=="tableofcontent"||t=="目录"||t=="目錄"||t=="tableofcontent";
}

// ── 章节结构识别：一次预扫，收集**四类**候选，再择优 ─────────────────────
//
// 为什么必须多源（2026-10-23 用本地两本书实测得出）：
//   · 《XianYiRen…》MOBI 7：0 个标题标签，但目录页里有 **19 条 `<a filepos=…>第一章</a>`**，
//     外加 21 个 `<mbp:pagebreak>`；
//   · 现代 Calibre 生成的 MOBI：正文直接带 `<h1>..<h6>`；
//   · kindlegen 的"标准"书：indx 二进制目录能用（但很多书只有 1 条，见用户案例）；
//   · 漫画/图片书：几乎没有文字，只能按分页点切。
// 任何**单一**来源都会在某些书上失败，所以先全收，再按可靠性择优：
//   filepos 链接 > 正文标题 > indx 目录 > 分页点（后者没有名字，用"第 N 节"）。
struct HeadingPoint{uint32_t at=0;std::string title;};
struct MobiChapterScan{
  std::vector<HeadingPoint> links;      // <a filepos=N>章名</a>
  std::vector<HeadingPoint> headings;   // <h1>..<h6>
  std::vector<uint32_t> pagebreaks;     // <mbp:pagebreak>
};
bool scanChapters(IReadFile& f,const std::vector<uint32_t>& offsets,uint16_t textCount,
                  uint16_t compression,uint16_t recordSize,uint16_t extras,uint32_t encoding,
                  HuffCdic* huff,MobiChapterScan& out){
  out= MobiChapterScan{};
  std::vector<uint8_t> record,plain;plain.reserve(recordSize);
  TextDecoder decoder(encoding);uint32_t decoded=0;
  bool inTag=false;std::string tag;int level=0;uint32_t at=0,tagAt=0;std::string title;
  bool inLink=false;uint32_t linkAt=0;std::string linkText;
  for(unsigned n=1;n<=textCount;++n){
    const auto bytes=offsets[n+1]-offsets[n];if(bytes>65536)return false;
    record.resize(bytes);
    if(!readExact(f,offsets[n],record.data(),bytes))return false;
    std::size_t size=0;
    if(!trimExtras(record,extras,size)||!unpack(record,size,compression,recordSize,plain,huff))return false;
    for(uint8_t b:plain){
      ++decoded;
      if(inTag){
        if(tag.size()<64)tag+=static_cast<char>(b);
        if(b!='>')continue;
        inTag=false;
        std::string t;for(char c:tag){if(c>='A'&&c<='Z')c=char(c+32);t+=c;}
        const bool closing=!t.empty()&&t[0]=='/';
        std::string name=t.substr(closing?1:0);
        // '>' 必须一起截断，否则 </a> 会解析成 "a>"（这个 bug 让 filepos 目录一条都收不到）。
        const auto slash=name.find_first_of(" \t\r\n/>");
        if(slash!=std::string::npos)name=name.substr(0,slash);
        if(name.size()==2&&name[0]=='h'&&name[1]>='1'&&name[1]<='6'){
          if(!closing){level=name[1]-'0';at=tagAt;title.clear();}
          else if(level){
            while(!title.empty()&&(title.back()==' '||title.back()=='\t'))title.pop_back();
            if(!title.empty()&&out.headings.size()<512)out.headings.push_back({at,title});
            level=0;
          }
        }else if(name=="a"){
          if(closing){
            if(inLink){
              while(!linkText.empty()&&(linkText.back()==' '||linkText.back()=='\t'))linkText.pop_back();
              // 只认"向前指"的链接（章目录）；脚注/索引会往回跳，直接忽略。
              if(!linkText.empty()&&linkAt>0&&out.links.size()<512&&
                 (out.links.empty()||linkAt>out.links.back().at))out.links.push_back({linkAt,linkText});
              inLink=false;
            }
          }else{
            std::uint32_t candidate=0;bool found=false;
            const auto pos=t.find("filepos");
            if(pos!=std::string::npos){
              auto i=pos+7;while(i<t.size()&&(t[i]=='='||t[i]=='"'||t[i]=='\''))++i;
              std::uint32_t value=0;bool digits=false;
              while(i<t.size()&&t[i]>='0'&&t[i]<='9'){value=value*10u+static_cast<std::uint32_t>(t[i]-'0');++i;digits=true;}
              if(digits){candidate=value;found=true;}
            }
            if(found){inLink=true;linkAt=candidate;linkText.clear();}
          }
        }else if(name=="mbp:pagebreak"){
          // 只记一次（原来这里还有一条 selfClosing 分支，会让每条分页记两遍）。
          if(!closing&&out.pagebreaks.size()<512)out.pagebreaks.push_back(decoded);
        }
        tag.clear();
        continue;
      }
      if(b=='<'){inTag=true;tagAt=decoded-1;tag.clear();continue;}
      if(level&&title.size()<120){
        if(b=='\n'||b=='\r')title+=' ';
        else if(b!='\t')title+=static_cast<char>(b<0x20?' ':b);
      }else if(inLink&&linkText.size()<120){
        if(b=='\n'||b=='\r')linkText+=' ';
        else if(b!='\t')linkText+=static_cast<char>(b<0x20?' ':b);
      }
    }
  }
  return true;
}

class Parser {
 public:
  EngineStatus run(IReadFile& f,const char* out_path){
    if(f.size()<78||f.size()>kMobiInputLimit)return bad("MOBI为空、截断或超过32MiB");
    std::array<uint8_t,78> h{};if(!readExact(f,0,h.data(),h.size()))return io();
    if(std::memcmp(h.data()+60,"BOOKMOBI",8)!=0)return bad("不是MOBI书籍");
    if(be16(h.data()+32)&1||be32(h.data()+72)!=0)return unsupported("不支持的Palm数据库布局");
    const uint16_t count=be16(h.data()+76);if(count<2||count>4096||78u+8u*count>=f.size())return bad("MOBI记录表无效");
    std::vector<uint32_t> offsets;offsets.reserve(count+1);std::array<uint8_t,8> entry{};
    for(unsigned n=0;n<count;++n){if(!readExact(f,78+8*n,entry.data(),8))return io();const auto at=be32(entry.data());
      if(at<78u+8u*count||at>=f.size()||(!offsets.empty()&&at<=offsets.back()))return bad("MOBI记录越界或重叠");offsets.push_back(at);}
    offsets.push_back(static_cast<uint32_t>(f.size()));
    if(offsets[1]-offsets[0]<132||offsets[1]-offsets[0]>65536)return bad("MOBI主记录大小无效");
    std::vector<uint8_t> r0(offsets[1]-offsets[0]);if(!readExact(f,offsets[0],r0.data(),r0.size()))return io();
    if(std::memcmp(r0.data()+16,"MOBI",4)!=0)return bad("缺少MOBI头");
    const auto header=be32(r0.data()+20);if(header<116||header>r0.size()-16)return bad("MOBI头长度无效");
    const auto compression=be16(r0.data()),textCount=be16(r0.data()+8),recordSize=be16(r0.data()+10);
    const auto total=be32(r0.data()+4),encoding=be32(r0.data()+28),version=be32(r0.data()+36);
    if(be16(r0.data()+12)!=0||(header>=160&&be32(r0.data()+172)!=0))return unsupported("加密MOBI不支持，请提供无DRM原书");
    // version 8 = 纯 KF8（AZW3 的主体）：正文不是 MOBI7 的线性文本记录，而是
    // 骨架+片段，走下面的 KF8 分支拼回来。其余版本仍走传统 MOBI7 路径，
    // 那一支的逻辑保持不动（老格式不受影响）。
    if(version<2||(version>7&&version!=8)||be32(r0.data()+24)!=2)return unsupported("当前仅支持传统MOBI正文，不支持字典/期刊");
    if(compression!=1&&compression!=2&&compression!=17480)return unsupported("MOBI压缩方式未知，暂不支持");
    if(encoding!=65001&&encoding!=1252)return unsupported("MOBI编码尚未支持（UTF-8或Windows-1252）");
    if(!textCount||textCount>=count||!total||total>textLimit||!recordSize||recordSize>recordLimit||uint64_t(recordSize)*textCount<total)return bad("MOBI正文计数或8MiB资源上限无效");
    const auto titleAt=be32(r0.data()+84),titleSize=be32(r0.data()+88);
    if(titleSize>4096||titleAt>r0.size()||titleSize>r0.size()-titleAt)return bad("MOBI书名越界");
    TextDecoder titleDecoder(encoding);std::string title;
    for(uint32_t i=0;i<titleSize;++i)if(!titleDecoder.push(r0[titleAt+i],title))return bad("MOBI书名编码损坏");
    if(!titleDecoder.complete())return bad("MOBI书名编码截断");if(title.empty())title="MOBI书籍";
    uint32_t coverIndex=UINT32_MAX;bool coverSeen=false;
    // EXTH 121 = BOUNDARY：combo（MOBI/KF8 混合）文件里"第二半（KF8）"的起始记录号。
    // 实测（2026-10-23，用户两本书）前半部分是完整可读的传统 MOBI，正文与插图都在
    // boundary 之前 ⇒ **接受混合版，只读前半部分**（Kindle 老设备同款策略；代价是
    // 没有 KF8 的新排版）。UINT32_MAX 表示不是混合版。
    uint32_t boundary=UINT32_MAX;
    if(be32(r0.data()+128)&64){
      const std::size_t at=16+header;if(r0.size()-at<12||std::memcmp(r0.data()+at,"EXTH",4))return bad("EXTH头缺失");
      const auto length=be32(r0.data()+at+4),entries=be32(r0.data()+at+8);
      if(length<12||length>r0.size()-at||entries>1024)return bad("EXTH长度无效");
      std::size_t pos=at+12;for(uint32_t i=0;i<entries;++i){if(at+length-pos<8)return bad("EXTH记录截断");const auto type=be32(r0.data()+pos),len=be32(r0.data()+pos+4);
        if(len<8||len>at+length-pos)return bad("EXTH记录越界");
        if(type==121){if(len!=12)return bad("EXTH BOUNDARY 长度无效");const auto value=be32(r0.data()+pos+8);if(value!=UINT32_MAX)boundary=value;}
        // EXTH 201 是相对首资源的零基偏移；只有正文 recindex 是一基索引。
        if(type==201){
          if(coverSeen||len!=12)return bad("MOBI封面声明重复或长度无效");
          coverSeen=true;
          const auto value=be32(r0.data()+pos+8);
          coverIndex=value;
        }
        pos+=len;}
    }
    // 混合版：正文必须整段落在 KF8 分界之前，否则读下去会解出 KF8 的记录。
    if(boundary!=UINT32_MAX&&(boundary<=textCount||boundary>count))return bad("MOBI/KF8 分界或正文计数无效");
    const uint16_t extras=header>=228?be16(r0.data()+242):0;
    // ── 纯 KF8：先把骨架/片段表读出来（章节边界按骨架切），老格式完全不进这个分支 ──
    const bool kf8=version==8;
    std::vector<K8Skeleton> k8Skels;std::vector<K8Fragment> k8Frags;
    std::vector<uint32_t> k8PartBytes;uint32_t k8Total=0;
    if(kf8){
      std::string why;
      if(!readKf8Tables(f,offsets,count,header,r0,k8Skels,k8Frags,k8PartBytes,k8Total,why))
        return unsupported(("AZW3（KF8）结构无法解析："+why).c_str());
      if(k8Skels.empty()||!k8Total)return bad("KF8 正文为空");
    }
    MobiIndex toc(f,offsets);std::set<uint32_t> targets;
    if(!kf8){
      const auto tocStatus=toc.read(header>=232?be32(r0.data()+244):UINT32_MAX,textCount,total);
      if(tocStatus!=EngineStatus::Ready){message="MOBI目录索引损坏、编码不支持或读取/资源失败";return tocStatus;}
      // 只有一条且标题是 "Table of Contents"/"目录" 这类占位：视为无二进制目录，
      // 让正文标题/链接/分页点来切章与生成目录。
      if(toc.chapters.size()==1 && isPlaceholderTocTitle(toc.chapters[0].title))toc.chapters.clear();
      for(const auto& c:toc.chapters)targets.insert(c.offset);
    }
    // 章节切分（2026-10-23）：**一个 TOC 章 = 一个 xhtml = 一个 spine 项**。
    // 不切的话整本书只有一个章，首屏必须把全书排完（实测 1.1 MB 小说首屏 43.9 s，
    // 其中渲染只占 1 s），而且左下角章名只能显示全书标题。切完首屏只排第一章。
    // 无 TOC 的书 starts 里只有 0 ⇒ 退回原来的单章行为。
    // 切点 = TOC 章起点 ∪ 每 kMobiMaxPartBytes 一个的细分点。
    //
    // ⚠️ 只按 TOC 切会出事（2026-10-23 真机）：MOBI 的 indx 偏移并不都是"干净的章起点"，
    // 切出来有的段几乎为空、有的段极大 ⇒ 大段排版撑爆 layout/index arena，第二次开书
    // 直接"处理书籍所需内存不足"。所以：① 相邻切点至少 kMobiMinPartBytes；
    // ② 每段再按 kMobiMaxPartBytes 细分；③ 真正落刀时还要过 HtmlText::readyToSplit()。
    // 切章依据：**优先正文标题**（`<h1>..<h6>`），没有才退回 indx。
    // indx 常常只有一条/偏移不可靠，直接用它会切出"整本一个 Chapter 1"（用户 2026-10-23）。
    // 预判哪些图片记录**用不了**（WebP/SVG 等不支持的编码、损坏、超限）：正文里遇到它们的 `<img>` 一律不输出。
    // 否则会留下悬空引用（包里没有该条目），排版阶段报"书籍结构或XML内容损坏"。
    const uint32_t imageStartEarly=be32(r0.data()+108);
    const uint32_t recordLimitEarly=boundary==UINT32_MAX?count:boundary;
    if(imageStartEarly&&imageStartEarly<=textCount)return bad("MOBI图片记录与正文重叠");
    const uint32_t imageRecords=imageStartEarly>textCount&&imageStartEarly<recordLimitEarly?recordLimitEarly-imageStartEarly:0;
    std::set<uint32_t> unsupportedImages;
    if(imageRecords){
      uint64_t probePixels=0;
      for(uint32_t idx=0;imageStartEarly+idx<recordLimitEarly;++idx){
        const auto number=imageStartEarly+idx;
        const auto bytes=offsets[number+1]-offsets[number];
        std::string mime;
        const auto status=validateImage(f,offsets[number],bytes,mime,probePixels);
        if(status==EngineStatus::StorageError)return io();
        if(status!=EngineStatus::Ready)unsupportedImages.insert(idx);
        mobiCooperate();
      }
    }
    // HUFF/CDIC 的字典整本书共用一份，解任意一条正文记录都要它 ⇒ 在读正文之前
    // 先装好。装不起来就是坏文件（记录越界 / 头不合法），直接给"损坏"而不是
    // "不支持"——用户看到的文案也能对上。
    HuffCdic huffCodec;
    HuffCdic* huff=nullptr;
    if(compression==17480){
      const auto huffAt=be32(r0.data()+0x70),huffNum=be32(r0.data()+0x74);
      if(!huffNum||huffAt+huffNum>count)return bad("MOBI Huff/CDIC 记录越界");
      if(!huffCodec.loadFrom(f,offsets,huffAt,huffNum))return bad("MOBI Huff/CDIC 字典损坏");
      huff=&huffCodec;
    }
    MobiChapterScan scan;
    if(!kf8)scanChapters(f,offsets,textCount,compression,recordSize,extras,encoding,huff,scan);
    // 章节边界：KF8 与 MOBI7 各算一套（老格式那段一个字都不动）。
    std::vector<uint32_t> starts{0};
    std::vector<std::pair<uint32_t,std::string>> titles;   // 切点 → 章名（nav 用）
    std::vector<uint32_t> boundaries;
    if(kf8){
      // KF8 的一个骨架 = 原书的一个 xhtml：骨架数不多时**一骨架一段**（目录最细），
      // 骨架太多（文集/合集动辄几百个）才按 64 KiB 合并，避免段数超过 kMobiMaxParts。
      const bool perSkeleton=k8Skels.size()<=kMobiMaxParts;
      uint32_t offset=0,lastCut=0;
      for(std::size_t i=0;i<k8Skels.size();++i){
        if(i&&(perSkeleton||offset-lastCut>=kMobiMaxPartBytes)){
          boundaries.push_back(offset);starts.push_back(offset);lastCut=offset;
        }
        offset+=k8PartBytes[i];
      }
      if(boundaries.size()>kMobiMaxParts)boundaries.resize(kMobiMaxParts);
    }else{
      const auto usePoints=[&](const std::vector<HeadingPoint>& list){
        for(const auto& h:list){
          if(h.at==0||h.at>=total)continue;
          if(h.at<=starts.back()+kMobiMinPartBytes)continue;   // 太近/回跳：跳过
          starts.push_back(h.at);titles.push_back({h.at,h.title});
        }
      };
      // 按可靠性择优（见 scanChapters 的注释）：filepos 目录 > 正文标题 > indx > 分页点。
      if(scan.links.size()>=2)usePoints(scan.links);
      else if(scan.headings.size()>=2)usePoints(scan.headings);
      else if(toc.chapters.size()>=2){
        std::vector<HeadingPoint> fromToc;
        for(const auto& c:toc.chapters)fromToc.push_back({c.offset,c.title});
        usePoints(fromToc);
      }
      if(starts.size()<2&&scan.pagebreaks.size()>=2){
        // 分页点兜底（漫画/无目录的书）：没有章名，用"第 N 节"，第一节沿用书名。
        for(std::size_t i=0;i<scan.pagebreaks.size();++i){
          const auto at=scan.pagebreaks[i];
          if(at==0||at>=total||at<=starts.back()+kMobiMinPartBytes)continue;
          starts.push_back(at);
          titles.push_back({at,i==0?title:("第 "+std::to_string(starts.size())+" 节")});
        }
      }
      std::sort(starts.begin(),starts.end());
      starts.erase(std::unique(starts.begin(),starts.end()),starts.end());
      std::sort(titles.begin(),titles.end(),[](const auto& a,const auto& b){return a.first<b.first;});
      // ⚠️ 切分触发点 = **章起点 + 每 64 KiB 的细分点**。
      // 曾经这里只放了细分点，结果 19 个章起点只被用来生成 nav 标题、正文却按 64 KiB 切，
      // 两边对不上 ⇒ nav 条目全部被丢弃 ⇒ 目录退回 "Chapter 1"（用户 2026-10-23 复现）。
      for(std::size_t i=1;i<starts.size();++i)boundaries.push_back(starts[i]);
      for(std::size_t i=0;i<starts.size();++i){
        const uint32_t begin=starts[i],end=i+1<starts.size()?starts[i+1]:static_cast<uint32_t>(total);
        for(uint32_t at=begin+kMobiMaxPartBytes;at<end;at+=kMobiMaxPartBytes)boundaries.push_back(at);
      }
      std::sort(boundaries.begin(),boundaries.end());
      boundaries.erase(std::unique(boundaries.begin(),boundaries.end()),boundaries.end());
      if(boundaries.size()>kMobiMaxParts)boundaries.resize(kMobiMaxParts);   // 防病态目录

    }
    const auto partName=[](std::size_t i){char b[32];std::snprintf(b,sizeof b,"text-%04u.xhtml",static_cast<unsigned>(i));return std::string(b);};
    ZipWriter zip(out_path);
    if(!zip.start()||!zip.add("mimetype","","application/epub+zip"))return io();
    std::size_t part=0,cutIdx=0;std::vector<uint32_t> partStarts{0};
    std::vector<std::pair<std::size_t,std::string>> partTitles;   // 节号 → 章名（nav 用）
    std::set<uint32_t> allImages;std::unique_ptr<HtmlText> html;uint32_t undrawable=0;
    const std::string pageHead="<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>"+escaped(title)+"</title></head><body><div>";
    const auto openPart=[&](std::size_t index){return zip.begin("OEBPS/"+partName(index),"application/xhtml+xml")&&zip.write(pageHead);};
    const auto closePart=[&]()->bool{
      if(!html||!html->finish())return false;
      if(!zip.write("</div></body></html>")||!zip.end()){
        html->ioFailed=true;
        return false;
      }
      allImages.insert(html->images.begin(),html->images.end());undrawable+=html->undrawable_;return true;
    };
    html.reset(new HtmlText(zip,&unsupportedImages,imageRecords));
    if(!openPart(0))return io();
    TextDecoder decoder(encoding);uint32_t decoded=0;
    std::vector<uint8_t> record,plain;plain.reserve(recordSize);std::string chars;
    // MOBI7 和 KF8 共用切章、锚点和解码流程，保证锚点与各自的正文位置对应。
    EngineStatus feedStatus=EngineStatus::Ready;std::string feedWhy;
    const auto feedFail=[&](EngineStatus status,const char* why){feedStatus=status;feedWhy=why;return false;};
    const auto ioWhy="MOBI原书读取或缓存写入失败/超出输出上限";
    const auto replay=[&](){message=feedWhy;return feedStatus;};
    const auto feed=[&](uint8_t b)->bool{
      // 先切章、再落锚点：锚点要留在新文件开头；落在上一章末尾会让目录跳转错位。
      // `decoder.complete()`：不能把一个多字节 UTF-8 字符劈成两半（后半节会以
      // 续字节开头 ⇒ 非法 UTF-8 ⇒ XML 解析失败）。
      if(cutIdx<boundaries.size()&&decoded>=boundaries[cutIdx]&&decoder.complete()&&html->readyToSplit()){
        if(!closePart())return feedFail(EngineStatus::StorageError,ioWhy);
        ++part;html.reset(new HtmlText(zip,&unsupportedImages,imageRecords));partStarts.push_back(decoded);
        // 这一刀本来是"哪个章起点"决定的（可能因为落在标签内部而晚了几字节）：
        // 用**原本的切点**去配章名，而不是拿实际落刀位置去猜。
        const auto wanted=boundaries[cutIdx];
        for(const auto& t:titles)if(t.first==wanted&&!t.second.empty()){partTitles.push_back({part,t.second});break;}
        if(!openPart(part))return feedFail(EngineStatus::StorageError,ioWhy);
        while(cutIdx<boundaries.size()&&boundaries[cutIdx]<=decoded)++cutIdx;
      }
      if(targets.count(decoded)&&(!decoder.complete()||!html->anchor(decoded)))
        return feedFail(html->ioFailed?EngineStatus::StorageError:EngineStatus::InvalidBook,
                        html->ioFailed?ioWhy:"MOBI目录位置落入编码、标记或隐藏内容内部");
      ++decoded;chars.clear();
      if(!decoder.push(b,chars))return feedFail(EngineStatus::InvalidBook,"MOBI正文编码损坏");
      for(char c:chars)if(!html->push(c))
        return feedFail(html->ioFailed?EngineStatus::StorageError:html->unsupported?EngineStatus::UnsupportedFormat:EngineStatus::InvalidBook,
                        html->ioFailed?ioWhy:html->unsupported?"MOBI外部图片/媒体尚未支持，请先转换为EPUB":"MOBI正文标记、嵌套或图片引用无效/超限");
      return true;
    };
    if(kf8){
      // KF8：逐骨架拼装 → 逐字节喂给同一个落地逻辑。单节缓冲实测最大 188 KB，
      // 超过 4 KiB 的分配会落到 PSRAM，不会挤内部堆。
      K8Text text(f,offsets,textCount,compression,recordSize,extras,huff);
      std::size_t fragAt=0,titleAt=0;uint32_t k8Offset=0;std::vector<uint8_t> k8Part;
      for(std::size_t i=0;i<k8Skels.size();++i){
        mobiProgress(zip.bytes(),f.size());mobiCooperate();
        std::string why;
        if(!assembleK8Part(text,k8Skels[i],k8Frags,fragAt,k8Part,why))return bad(("KF8 "+why).c_str());
        if(k8Part.size()!=k8PartBytes[i])return bad("KF8 单节长度与索引不符");
        // 章名要在**切这一刀之前**进表：切点就在这一节的首字节。
        if(titleAt<boundaries.size()&&boundaries[titleAt]==k8Offset){
          const auto name=k8PartTitle(k8Part);
          if(!name.empty()&&name!="未知")titles.push_back({k8Offset,name});
          ++titleAt;
        }
        // 每个骨架都是一份独立 xhtml，自带 `<?xml …?>` / `<!DOCTYPE>` 壳。
        // HtmlText 只接受正文标记（XML 声明会被判非法），这里把壳整体跳过；
        // 跳过的字节仍然计入解码位置，章节切点才和 k8PartBytes 对得上。
        std::size_t at=0;
        for(;;){
          while(at<k8Part.size()&&(k8Part[at]=='\n'||k8Part[at]=='\r'||k8Part[at]==' '||k8Part[at]=='\t'))++at;
          if(at+1<k8Part.size()&&k8Part[at]=='<'&&k8Part[at+1]=='?'){
            std::size_t close=at;
            while(close+1<k8Part.size()&&!(k8Part[close]=='?'&&k8Part[close+1]=='>'))++close;
            if(close+1>=k8Part.size())break;
            at=close+2;continue;
          }
          if(at+1<k8Part.size()&&k8Part[at]=='<'&&k8Part[at+1]=='!'){
            std::size_t close=at;
            while(close<k8Part.size()&&k8Part[close]!='>')++close;
            if(close>=k8Part.size())break;
            at=close+1;continue;
          }
          break;
        }
        decoded+=static_cast<uint32_t>(at);
        for(std::size_t k=at;k<k8Part.size();++k)if(!feed(k8Part[k]))return replay();
        k8Offset+=static_cast<uint32_t>(k8Part.size());
      }
    }else{
      for(unsigned n=1;n<=textCount;++n){
        mobiProgress(zip.bytes(),f.size());
        const auto bytes=offsets[n+1]-offsets[n];if(bytes>65536)return bad("MOBI压缩记录超过64KiB");
        mobiCooperate();
        record.resize(bytes);if(!readExact(f,offsets[n],record.data(),bytes))return io();std::size_t size=0;
        if(!trimExtras(record,extras,size)||!unpack(record,size,compression,recordSize,plain,huff)||plain.size()>total-decoded)return bad("MOBI压缩流或尾部记录损坏");
        for(uint8_t b:plain)if(!feed(b))return replay();
      }
    }
    const uint32_t textTotal=kf8?k8Total:total;
    if(decoded!=textTotal||!decoder.complete())return bad("MOBI正文长度或编码截断");
    if(!closePart()){
      if(html->ioFailed)return io();
      if(html->onlySkippedImages())return unsupported("MOBI插图均为暂不支持的图片格式（仅支持JPEG/PNG/GIF）");
      return bad("MOBI正文为空或标记截断");
    }
    const std::size_t partCount=part+1;
    std::string textManifest,spineItems;
    for(std::size_t i=0;i<partCount;++i){
      const auto name=partName(i);
      textManifest+="<item id=\"text-"+std::to_string(i)+"\" href=\""+name+"\" media-type=\"application/xhtml+xml\"/>";
      spineItems+="<itemref idref=\"text-"+std::to_string(i)+"\"/>";
    }
    const bool coverOnly=coverIndex!=UINT32_MAX&&!allImages.count(coverIndex);
    std::vector<uint32_t> images(allImages.begin(),allImages.end());
    if(coverOnly)images.push_back(coverIndex); // optional cover cannot consume required body-image budget first
    if(images.size()>kMaxBodyImages)return bad("MOBI图片数量超过上限（2048）");
    const uint32_t imageStart=be32(r0.data()+108);std::string manifest;uint64_t pixels=0;
    std::size_t imagesWritten=0;   // 诊断：失败时报"写到第几张"
    for(uint32_t index:images){
      mobiCooperate();
      mobiProgress(zip.bytes(),f.size());
      const bool optionalCover=coverOnly&&index==coverIndex;
      // 混合版：图片只能取 boundary 之前的记录；落在 KF8 段里的直接跳过（引擎侧
      // 现在会把缺失的正文图当"跳过这张"处理，不会因此整本打不开）。
      const uint32_t recordLimit=boundary==UINT32_MAX?count:boundary;
      if(imageStart<=textCount||imageStart>=recordLimit||index>=recordLimit-imageStart){
        if(optionalCover||boundary!=UINT32_MAX)continue;
        return bad("MOBI图片记录越界或与正文重叠");
      }
      const auto number=imageStart+index,bytes=offsets[number+1]-offsets[number];std::string mime;
      if(unsupportedImages.count(index))continue;      // 预扫已判定不可用，别再验一遍
      const auto status=validateImage(f,offsets[number],bytes,mime,pixels);
      if(status!=EngineStatus::Ready){
        // 单张图的问题（WebP/SVG 等不支持的编码、损坏、超限）**只跳过这张**，不再
        // 拒绝整本书 —— 实测小说里带一张不支持的图、漫画卷里每张 JPEG 尾部有填充，按老逻辑
        // 整本都读不了。只有真正的存储错误才中止（那是介质/IO 问题，跳过会掩盖故障）。
        // 页面上的引用仍留着，引擎侧的 skipBodyImage 会把这处渲染成"没有这张图"。
        if(status!=EngineStatus::StorageError)continue;
        message="MOBI图片读取失败";return status;
      }
      const auto name=imageName(index);
      if(!zip.begin("OEBPS/"+name,mime)){
        // 到这里多半是**条目表满**或名字非法；以前只回一句"写入失败"，看不出是哪一种。
        message="MOBI图片条目无法创建（第 "+std::to_string(imagesWritten)+" 张，已写 "+
                std::to_string(zip.bytes()/1024)+" KiB / 上限 "+std::to_string(booknorm::kEntryCount)+" 条）";
        return EngineStatus::StorageError;
      }
      std::array<uint8_t,4096> chunk{};
      for(uint32_t at=0;at<bytes;){
        const auto n=std::min<uint32_t>(chunk.size(),bytes-at);
        if(!readExact(f,uint64_t(offsets[number])+at,chunk.data(),n)){message="MOBI图片读取失败（原书 I/O）";return EngineStatus::StorageError;}
        if(!zip.write(chunk.data(),n)){
          // 关键区分：**卡写满/超输出上限** 与 **条目表满** 都落在这里，但处理方式完全不同。
          message="MOBI写卡失败（第 "+std::to_string(imagesWritten)+" 张 "+name+"，已写 "+
                  std::to_string(zip.bytes()/1024)+" KiB，输出上限 "+std::to_string(booknorm::kOutputLimit/1024)+" KiB）";
          return EngineStatus::StorageError;
        }
        at+=n;
      }
      if(!zip.end())return io();
      ++imagesWritten;
      manifest+="<item id=\""+name+"\" href=\""+name+"\" media-type=\""+mime+"\""+(index==coverIndex?" properties=\"cover-image\"":"")+"/>";
    }
    // KF8 没有 MOBI7 的 indx 目录：只要切出了带名字的节，就要出 nav，
    // 否则引擎取不到章名，目录退化成 "Chapter N"。
    if(!toc.chapters.empty()||!partTitles.empty()){
      std::string nav="<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\"><head><title>目录</title></head><body><nav epub:type=\"toc\"><ol>";
      // 目录位置与物理切章独立：零偏移、短章和同位置别名也必须保留。
      // 单条占位 NCX 仍允许正文标题/目录链接提供已有的章节名称。
      if(toc.chapters.size()>1||partTitles.empty()){
        for(const auto& chapter:toc.chapters){
          const auto upper=std::upper_bound(partStarts.begin(),partStarts.end(),chapter.offset);
          const auto index=static_cast<std::size_t>(upper-partStarts.begin()-1);
          nav+="<li><a href=\""+partName(index)+"#mobi-pos-"+std::to_string(chapter.offset)+"\">"+escaped(chapter.title)+"</a></li>";
        }
      }else{
        for(const auto& item:partTitles)
          nav+="<li><a href=\""+partName(item.first)+"\">"+escaped(item.second)+"</a></li>";
      }
      nav+="</ol></nav></body></html>";if(!zip.add("OEBPS/nav.xhtml","application/xhtml+xml",nav))return io();
      manifest+="<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>";
    }
    if(!zip.add("META-INF/container.xml","","<?xml version=\"1.0\"?><container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\"><rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>")||
       !zip.add("OEBPS/content.opf","","<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"book\"><metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:title>"+escaped(title)+"</dc:title><dc:identifier id=\"book\">mobi-v17</dc:identifier><dc:language>zh</dc:language></metadata><manifest>"+textManifest+manifest+"</manifest><spine>"+spineItems+"</spine></package>")||!zip.finish())return io();
    message=kf8?"AZW3（KF8）正文/图片解析完成（只读正文流；复杂样式未保留）":
            (toc.chapters.empty()?"MOBI正文/图片解析完成（无二进制目录；复杂样式未保留）":"MOBI正文/图片/二进制目录解析完成（复杂样式未保留）");
    if(boundary!=UINT32_MAX)message+="（MOBI/KF8 混合版：仅读取传统 MOBI 部分）";
    // 章节识别结果写进诊断串：出问题时能一眼看出"识别到几条 / 切了几段"，
    // 不用再靠猜（source: 链接/标题/indx/分页）。
    message+="；章节 目录="+std::to_string(partTitles.size())+" 段="+std::to_string(partCount)+
             " (链接"+std::to_string(scan.links.size())+" 标题"+std::to_string(scan.headings.size())+
             " 分页"+std::to_string(scan.pagebreaks.size())+" indx"+std::to_string(toc.chapters.size())+")";
    // 画不出来的流图（kindle:flow: / 内嵌 SVG）会被丢掉，正文照常可读。记下张数，
    // 以后"某本书这里少一张图"能直接对上原因，不用再猜。
    if(undrawable)message+="；跳过流/SVG图="+std::to_string(undrawable);
    return EngineStatus::Ready;
  }
  std::string message;
 private:
  EngineStatus bad(const char* s){message=s;return EngineStatus::InvalidBook;}
  EngineStatus unsupported(const char* s){message=s;return EngineStatus::UnsupportedFormat;}
  EngineStatus io(){message="MOBI原书读取或缓存写入失败/超出输出上限";return EngineStatus::StorageError;}
};
}

// Public entry (global namespace; declared in book_normalize.cc)
NormStatus NormalizeMobiToEpub(IReadFile& f, const char* out_path, std::string& diagnostic,
                               const NormProgress& progress) {
    s_progress = progress ? &progress : nullptr;
    NormStatus status = NormStatus::InvalidBook;
    try {
        Parser p;
        status = p.run(f, out_path);
        diagnostic = p.message;
    } catch (const std::bad_alloc&) {
        diagnostic = "MOBI解析内存不足";
        status = NormStatus::OutOfMemory;
    }
    s_progress = nullptr;
    return status;
}

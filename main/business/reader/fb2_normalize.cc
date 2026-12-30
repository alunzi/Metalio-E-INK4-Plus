#include "book_normalize_internal.h"

#include <expat.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <cctype>
#include <limits>
#include <new>
#include <set>
#include <string_view>

#if defined(ESP_PLATFORM)
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

// Ported from lenmory_y1 firmware/reader_engine/Fb2Normalizer.cpp.
using booknorm::ZipWriter;

namespace {

constexpr const char* kNamespace = "http://www.gribuser.ru/xml/fictionbook/2.0";
constexpr const char* kXlinkHref = "http://www.w3.org/1999/xlink|href";
constexpr uint64_t kFb2InputLimit = 64ull * 1024 * 1024;
using Fb2Tick = void (*)(void* ctx);

void Fb2Cooperate(void*) {
#if defined(ESP_PLATFORM)
    vTaskDelay(1);
#endif
}


std::string escape(std::string_view input) {
  std::string out;
  for (const auto c : input) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      default: out += c;
    }
  }
  return out;
}
bool space(char c) { return c==' ' || c=='\n' || c=='\r' || c=='\t'; }
std::string compact(const std::string& text) {
  std::string out; bool gap=false;
  for (char c:text) {
    if (space(c)) gap=!out.empty();
    else { if(gap)out+=' '; out+=c; gap=false; }
  }
  return out;
}
const char* attribute(const char** atts,const char* key) {
  for (std::size_t i=0;atts && atts[i];i+=2)
    if(std::strcmp(atts[i],key)==0)return atts[i+1];
  return "";
}
std::string imageName(std::string_view id) {
  if (id.empty() || id.size()>96) return {};
  static constexpr char hex[]="0123456789abcdef";
  std::string out="i-";
  for(unsigned char c:id){out+=hex[c>>4];out+=hex[c&15];}
  return out; // no user-provided path segments, extensions or traversal
}


struct Chapter {std::string file,title;};
struct Node {std::string name,tag;};
class Parser {
 public:
  explicit Parser(const char* outPath,const NormProgress& progress,Fb2Tick tick=nullptr,void* tickContext=nullptr)
      :zip(outPath),progress_(progress),tick_(tick),tickContext_(tickContext){}
  ~Parser(){if(xml)XML_ParserFree(xml);}
  EngineStatus parse(IReadFile& file){
    if(file.size()==0 || file.size()>kFb2InputLimit)return fail("FB2为空或超过64MiB上限");
    if(!zip.start() || !zip.add("mimetype","", "application/epub+zip"))return io();
    xml=XML_ParserCreateNS(nullptr,'|');if(!xml)return fail("FB2解析内存不足",EngineStatus::OutOfMemory);
    XML_SetUserData(xml,this);
    XML_SetUnknownEncodingHandler(xml,encodingCallback,nullptr);
    XML_SetElementHandler(xml,startCallback,endCallback);XML_SetCharacterDataHandler(xml,textCallback);
    XML_SetStartDoctypeDeclHandler(xml,doctypeCallback);XML_SetExternalEntityRefHandler(xml,externalCallback);
    XML_SetParamEntityParsing(xml,XML_PARAM_ENTITY_PARSING_NEVER);
    std::array<char,16384> chunk{};
    uint64_t nextTick=256*1024;
    for(uint64_t offset=0;;){
      const auto n=file.readAt(offset,chunk.data(),static_cast<uint32_t>(std::min<uint64_t>(chunk.size(),file.size()-offset)));
      if(n<0 || (n==0 && offset<file.size()))return io();
      offset+=static_cast<uint32_t>(n);
      // 大文件转换会独占主循环几十秒~一两分钟：按 256 KiB 节流让出一次，让 idle
      // 任务跑一拍（设备端传 delay(1)），否则任务看门狗会复位。
      if(tick_&&offset>=nextTick){tick_(tickContext_);nextTick=offset+256*1024;}
      if(XML_Parse(xml,chunk.data(),n,offset==file.size())==XML_STATUS_ERROR){
        if(status!=EngineStatus::Ready)return status;
        if(XML_GetErrorCode(xml)==XML_ERROR_NO_MEMORY)return fail("FB2 OOM",EngineStatus::OutOfMemory);
        return fail(XML_GetErrorCode(xml)==XML_ERROR_UNKNOWN_ENCODING ? "FB2编码尚不支持（支持UTF-8/UTF-16/Windows-1251及Expat内置编码）" : "FB2 XML结构损坏",
                    XML_GetErrorCode(xml)==XML_ERROR_UNKNOWN_ENCODING ? EngineStatus::UnsupportedFormat : EngineStatus::InvalidBook);
      }
      if(status!=EngineStatus::Ready)return status;
      // Reject very large incomplete tokens instead of feeding the entire file
      // into Expat's growing token buffer (not a total-heap accounting claim).
      const auto parsed=XML_GetCurrentByteIndex(xml);
      if(parsed>=0 && offset-static_cast<uint64_t>(parsed)>16384)return fail("FB2单个XML标记过长");
      if(progress_ && file.size()){
        const int pct=static_cast<int>(std::min<uint64_t>(99, offset*100ull/file.size()));
        if(pct!=lastPercent_){lastPercent_=pct;progress_(pct);}
      }
      if(offset==file.size())break;
    }
    if(!rootSeen || !mainBody || !hasMainContent || chapters.empty() || !stack.empty())return fail("FB2缺少有效正文");
    if(!endChapter())return io();
    for(const auto& ref:references)if(!binaries.count(ref))return fail("FB2图片引用缺失");
    title=compact(title);if(title.empty())title="FB2书籍";
    if(language.empty())language="zh";
    if(!package() || !zip.finish())return io();
    message="FB2流式解析完成";return EngineStatus::Ready;
  }
  std::string message;
 private:
  EngineStatus fail(const std::string& why,EngineStatus code=EngineStatus::InvalidBook){
    if(status==EngineStatus::Ready){message=why;status=code;if(xml)XML_StopParser(xml,XML_FALSE);}
    return status;
  }
  EngineStatus io(){return fail("FB2缓存写入或原书读取失败/超出资源上限",EngineStatus::StorageError);}
  bool write(const std::string& value){if(status!=EngineStatus::Ready)return false;if(!zip.write(value)){io();return false;}return true;}
  bool in(const char* name)const{for(const auto& node:stack)if(node.name==name)return true;return false;}
  bool titleInfo()const{return stack.size()>=3 && stack[1].name=="description" && stack[2].name=="title-info";}
  bool startChapter(const std::string& label){
    if(chapters.size()>=512){fail("FB2章节数量超过512");return false;}
    Chapter chapter{"c"+std::to_string(chapters.size())+".xhtml",label};
    if(!zip.begin("OEBPS/"+chapter.file,"application/xhtml+xml")){io();return false;}
    chapters.push_back(chapter);chapterOpen=true;
    return write("<?xml version=\"1.0\" encoding=\"UTF-8\"?><html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>FB2</title></head><body>");
  }
  bool endChapter(){
    if(!chapterOpen)return true;
    if(!write("</body></html>") || !zip.end()){io();return false;}
    chapterOpen=false;return true;
  }
  std::string reference(const char** atts){
    const std::string href=attribute(atts,kXlinkHref);
    if(href.size()<2 || href[0]!='#'){fail("FB2图片必须引用本书内嵌资源");return {};}
    auto name=imageName(std::string_view(href).substr(1));
    if(name.empty() || references.size()>=512){fail("FB2图片引用过长或过多");return {};}
    references.insert(name);return name;
  }
  void start(const char* qualified,const char** atts){
    if(status!=EngineStatus::Ready)return;
    std::string name=qualified;const auto sep=name.find('|');
    if(sep!=std::string::npos){
      if(name.substr(0,sep)!=kNamespace){fail("FB2含不支持的内容命名空间",EngineStatus::UnsupportedFormat);return;}
      name.erase(0,sep+1);
    }
    if(stack.size()>=64 || ++nodes>1000000 || name.size()>128){fail("FB2结构过深或节点过多");return;}
    for(std::size_t i=0;atts && atts[i];i+=2)if(std::strlen(atts[i])>256 || std::strlen(atts[i+1])>4096){fail("FB2属性过长");return;}
    if(stack.empty()){
      if(name!="FictionBook" || rootSeen){fail("不是FB2 FictionBook文档");return;}
      rootSeen=true;
    }
    const auto parent=stack.empty()?std::string{}:stack.back().name;
    stack.push_back({name,{}});
    if(binary){fail("FB2 binary内部不允许XML元素");return;}
    if(name=="binary" && stack.size()==2){
      if(!endChapter())return;
      const auto id=imageName(attribute(atts,"id"));const std::string mime=attribute(atts,"content-type");
      if(id.empty() || !binaries.insert(id).second){fail("FB2图片ID为空、过长或重复");return;}
      if(mime!="image/png" && mime!="image/jpeg"){fail("FB2内嵌资源当前仅支持PNG/JPEG",EngineStatus::UnsupportedFormat);return;}
      if(!zip.begin("OEBPS/"+id,mime)){io();return;}
      binary=true;quadSize=0;endedBase64=false;binaryBytes=0;binaryMime=mime;binaryHeader.fill(0);return;
    }
    if(name=="image" && titleInfo() && in("coverpage")){cover=reference(atts);return;}
    if(name=="body" && stack.size()==2){
      if(!endChapter())return;
      if(++bodyCount>2){fail("FB2正文体超过当前上限");return;}
      mainBody=true;bodyDepth=stack.size();
      if(bodyCount==1 && !cover.empty()){
        if(!startChapter("封面"))return;
        write("<p><img src=\""+cover+"\"/></p>");if(!endChapter())return;
      }
      return;
    }
    if(!bodyDepth)return;
    if(name=="section" && stack.size()==bodyDepth+1){
      if(!endChapter() || !startChapter(bodyCount>1?"附注":"章节 "+std::to_string(chapters.size()+1)))return;
    }else if(!chapterOpen){if(!startChapter(bodyCount>1?"附注":"序言"))return;}
    if(bodyCount==1 && name!="body")hasMainContent=true;
    if(name=="image"){
      const auto ref=reference(atts);if(status==EngineStatus::Ready)write("<img src=\""+ref+"\"/>");return;
    }
    if(name=="empty-line"){write("<p><br/></p>");return;}
    auto& tag=stack.back().tag;
    if(name=="title"){
      const auto level=std::count_if(stack.begin(),stack.end(),[](const auto& node){return node.name=="section";});
      tag="h"+std::to_string(std::clamp<std::size_t>(level,1,6));
      if(stack.size()==bodyDepth+2 && parent=="section"){titleDepth=stack.size();chapters.back().title.clear();}
    }else if(name=="p" || name=="v" || name=="subtitle" || name=="text-author")tag=in("title")?"span":"p";
    else if(name=="strong")tag="strong";
    else if(name=="emphasis")tag="em";
    else if(name=="strikethrough")tag="s";
    else if(name=="sup" || name=="sub" || name=="code")tag=name;
    else if(name=="section" || name=="poem" || name=="stanza")tag="div";
    else if(name=="cite" || name=="epigraph")tag="blockquote";
    else if(name=="table" || name=="tr" || name=="td" || name=="th")tag=name;
    else if(name=="a" || name=="style")tag="span"; // retain text; no external navigation
    else {fail("FB2正文含未支持元素："+name,EngineStatus::UnsupportedFormat);return;}
    write("<"+tag+">");
  }
  void end(){
    if(status!=EngineStatus::Ready || stack.empty())return;
    const auto node=stack.back();
    if(binary && node.name=="binary"){
      if(quadSize || !binaryBytes){fail("FB2内嵌图片Base64不完整");return;}
      const uint8_t signature[]{0x89,'P','N','G','\r','\n',0x1a,'\n'};
      if((binaryMime=="image/png" && (binaryBytes<26 || !std::equal(std::begin(signature),std::end(signature),binaryHeader.begin()) || std::memcmp(binaryHeader.data()+12,"IHDR",4)!=0)) ||
         (binaryMime=="image/jpeg" && (binaryBytes<4 || binaryHeader[0]!=0xff || binaryHeader[1]!=0xd8 || binaryHeader[2]!=0xff))){fail("FB2内嵌图片头与声明格式不匹配");return;}
      if(!flushBinary() || !zip.end()){io();return;}binary=false;
    }else if(bodyDepth){
      if(!node.tag.empty())write("</"+node.tag+">");
      if(titleDepth==stack.size()){
        chapters.back().title=compact(chapters.back().title);
        if(chapters.back().title.empty())chapters.back().title="章节";
        titleDepth=0;
      }
      if(node.name=="body" && stack.size()==bodyDepth){endChapter();bodyDepth=0;}
    }
    if(titleInfo() && in("author") && (node.name=="first-name" || node.name=="middle-name" || node.name=="last-name")){
      if(author.size()>=4096){fail("FB2作者元数据过长");return;}author+=' ';
    }
    stack.pop_back();
  }
  bool flushBinary(){
    if(binaryBufferSize && !zip.write(binaryBuffer.data(),binaryBufferSize))return false;
    binaryBufferSize=0;return true;
  }
  void decode(const char* text,int len){
    // 查表 O(1)：整本漫画几十 MB 的 Base64 不能每字符做一次线性 find。
    static const auto table=[]{
      std::array<int8_t,256> t{};t.fill(-1);
      static constexpr char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
      for(int i=0;i<64;++i)t[static_cast<unsigned char>(alphabet[i])]=static_cast<int8_t>(i);
      t[static_cast<unsigned char>('=')]=64;
      return t;
    }();
    for(int i=0;i<len && status==EngineStatus::Ready;++i){
      const auto c=static_cast<unsigned char>(text[i]);
      if(c==' '||c=='\n'||c=='\r'||c=='\t')continue;
      const int value=table[c];
      if(endedBase64 || value<0){fail("FB2图片Base64编码损坏");return;}
      quad[quadSize++]=static_cast<uint8_t>(value);
      if(quadSize!=4)continue;
      if(quad[0]==64 || quad[1]==64 || (quad[2]==64 && (quad[3]!=64 || (quad[1]&15))) || (quad[3]==64 && quad[2]!=64 && (quad[2]&3))){fail("FB2图片Base64填充非法");return;}
      const uint8_t bytes[]{static_cast<uint8_t>((quad[0]<<2)|(quad[1]>>4)),static_cast<uint8_t>((quad[1]<<4)|(quad[2]>>2)),static_cast<uint8_t>((quad[2]<<6)|quad[3])};
      const auto count=quad[2]==64?1:quad[3]==64?2:3;
      for(int j=0;j<count;++j){
        if(binaryBytes<binaryHeader.size())binaryHeader[binaryBytes]=bytes[j];
        binaryBuffer[binaryBufferSize++]=bytes[j];++binaryBytes;
        if(binaryBufferSize==binaryBuffer.size() && !flushBinary()){io();return;}
      }
      endedBase64=quad[3]==64;quadSize=0;
    }
  }
  void text(const char* data,int len){
    if(status!=EngineStatus::Ready)return;
    if(binary){decode(data,len);return;}
    if(stack.empty())return;
    const std::string_view value(data,static_cast<std::size_t>(len));
    auto append=[&](std::string& target,std::size_t limit){if(target.size()+value.size()>limit)fail("FB2标题或元数据过长");else target.append(value);};
    if(titleInfo()){
      const auto& name=stack.back().name;
      if(name=="book-title")append(title,4096);
      if(name=="lang")append(language,64);
      if(in("author") && (name=="first-name" || name=="middle-name" || name=="last-name" || name=="nickname"))append(author,4096);
    }
    if(titleDepth)append(chapters.back().title,512);
    if(bodyDepth && chapterOpen)write(escape(value));
  }
  bool package(){
    std::string manifest,spine,toc;
    for(std::size_t i=0;i<zip.entries.size();++i){const auto& e=zip.entries[i];if(e.mime.empty())continue;
      manifest+="<item id=\"r"+std::to_string(i)+"\" href=\""+escape(e.name.substr(6))+"\" media-type=\""+e.mime+"\"";
      if(e.name=="OEBPS/"+cover)manifest+=" properties=\"cover-image\"";
      manifest+="/>";
      for(const auto& c:chapters)if(e.name=="OEBPS/"+c.file)spine+="<itemref idref=\"r"+std::to_string(i)+"\"/>";
    }
    for(const auto& c:chapters)toc+="<li><a href=\""+c.file+"\">"+escape(c.title)+"</a></li>";
    manifest+="<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>";
    const std::string opf="<?xml version=\"1.0\"?><package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"id\"><metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:identifier id=\"id\">y1-fb2-v2</dc:identifier><dc:title>"+escape(title)+"</dc:title><dc:creator>"+escape(compact(author))+"</dc:creator><dc:language>"+escape(compact(language))+"</dc:language></metadata><manifest>"+manifest+"</manifest><spine>"+spine+"</spine></package>";
    return zip.add("META-INF/container.xml","","<?xml version=\"1.0\"?><container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\"><rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>") &&
      zip.add("OEBPS/content.opf","",opf) &&
      zip.add("OEBPS/nav.xhtml","","<?xml version=\"1.0\"?><html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\"><head><title>目录</title></head><body><nav epub:type=\"toc\"><ol>"+toc+"</ol></nav></body></html>");
  }
  template<class F> static void callback(void* p,F action){
    auto& parser=*static_cast<Parser*>(p);
    try {action(parser);}catch(const std::bad_alloc&){parser.fail("FB2 OOM",EngineStatus::OutOfMemory);}
  }
  static void XMLCALL startCallback(void* p,const char* n,const char** a){callback(p,[&](Parser& parser){parser.start(n,a);});}
  static void XMLCALL endCallback(void* p,const char*){callback(p,[](Parser& parser){parser.end();});}
  static void XMLCALL textCallback(void* p,const char* t,int n){callback(p,[&](Parser& parser){parser.text(t,n);});}
  static void XMLCALL doctypeCallback(void* p,const char*,const char*,const char*,int){static_cast<Parser*>(p)->fail("FB2不允许DTD或外部实体",EngineStatus::UnsupportedFormat);}
  static int XMLCALL externalCallback(XML_Parser,const char*,const char*,const char*,const char*){return XML_STATUS_ERROR;}
  static int XMLCALL encodingCallback(void*,const char* name,XML_Encoding* info){
    std::string encoding=name;
    std::transform(encoding.begin(),encoding.end(),encoding.begin(),[](unsigned char c){return std::tolower(c);});
    if(encoding!="windows-1251" && encoding!="cp1251")return XML_STATUS_ERROR;
    // Encoding facts from Unicode's Microsoft CP1251 mapping; 0x98 undefined.
    constexpr int middle[]{
      0x0402,0x0403,0x201a,0x0453,0x201e,0x2026,0x2020,0x2021,
      0x20ac,0x2030,0x0409,0x2039,0x040a,0x040c,0x040b,0x040f,
      0x0452,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
      -1,0x2122,0x0459,0x203a,0x045a,0x045c,0x045b,0x045f,
      0x00a0,0x040e,0x045e,0x0408,0x00a4,0x0490,0x00a6,0x00a7,
      0x0401,0x00a9,0x0404,0x00ab,0x00ac,0x00ad,0x00ae,0x0407,
      0x00b0,0x00b1,0x0406,0x0456,0x0491,0x00b5,0x00b6,0x00b7,
      0x0451,0x2116,0x0454,0x00bb,0x0458,0x0405,0x0455,0x0457};
    for(int i=0;i<128;++i)info->map[i]=i;
    for(int i=128;i<192;++i)info->map[i]=middle[i-128];
    for(int i=192;i<256;++i)info->map[i]=0x0410+i-192;
    info->data=nullptr;info->convert=nullptr;info->release=nullptr;return XML_STATUS_OK;
  }
  XML_Parser xml=nullptr;ZipWriter zip;EngineStatus status=EngineStatus::Ready;
  const NormProgress& progress_;int lastPercent_=-1;
  std::vector<Node> stack;std::vector<Chapter> chapters;std::set<std::string> binaries,references;
  std::string title,language,author,cover,binaryMime;
  std::size_t bodyDepth=0,titleDepth=0,nodes=0;unsigned bodyCount=0;
  bool rootSeen=false,mainBody=false,hasMainContent=false,chapterOpen=false,binary=false,endedBase64=false;
  std::array<uint8_t,4> quad{};std::size_t quadSize=0,binaryBufferSize=0;uint32_t binaryBytes=0;
  std::array<uint8_t,4096> binaryBuffer{};
  std::array<uint8_t,32> binaryHeader{};
  Fb2Tick tick_=nullptr;
  void* tickContext_=nullptr;
};
}  // namespace

NormStatus NormalizeFb2ToEpub(IReadFile& original,const char* out_path,std::string& diagnostic,
                              const NormProgress& progress){
  try {Parser parser(out_path,progress,Fb2Cooperate,nullptr);const auto status=parser.parse(original);diagnostic=parser.message;return status;}
  catch(const std::bad_alloc&){diagnostic="FB2 OOM";return EngineStatus::OutOfMemory;}
}

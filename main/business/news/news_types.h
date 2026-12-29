#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// 今日头条数据模型：NAS 契约 v2（docs/20261229_03 §2/§4）
// - NewsIndex：轻索引（无正文），固定容量，整体由调用方放 PSRAM；
// - NewsItem：单篇正文，按需从 /api/news/article/{id}.json 拉取，SD 缓存复用。

static constexpr size_t kNewsMaxIndexItems = 300;  // 索引条目上限（NAS NEWS_MAX_ITEMS 最大 300）
static constexpr size_t kNewsMaxCategories = 10;   // 分类数量上限

struct NewsImage {
    std::string url;
    int w = 0;
    int h = 0;

    bool Valid() const {
        return !url.empty();
    }
};

enum class NewsBlockType : uint8_t {
    Paragraph,
    Heading,
    List,
    Image,
    Quote,
};

struct NewsBlock {
    NewsBlockType type = NewsBlockType::Paragraph;
    std::string text;                 // p / h / quote
    std::vector<std::string> items;   // li
    NewsImage image;                  // image
    std::string caption;              // image
};

struct NewsItem {
    std::string id;
    std::string title;
    std::string source;
    std::string category;
    std::string published_at;
    std::string url;
    std::string digest;
    uint8_t read_min = 1;
    NewsImage cover;
    std::vector<NewsBlock> blocks;
};

struct NewsIndexThumb {
    char url[512];
    uint16_t w;
    uint16_t h;

    bool Valid() const {
        return url[0] != '\0';
    }
};

struct NewsIndexItem {
    char id[20];
    char title[161];
    char source[61];
    char category[31];
    char published_at[40];
    char digest[241];
    uint16_t read_min;
    uint8_t ai;
    uint8_t reserved;
    NewsIndexThumb thumb;
};

struct NewsCategoryCount {
    char name[31];
    uint16_t count;
    uint16_t reserved;
};

struct NewsIndex {
    char date[16];
    char updated_at[40];
    uint16_t total;
    uint16_t count;  // 实际写入 items 的条数
    uint8_t category_count;
    uint8_t reserved[3];
    NewsCategoryCount categories[kNewsMaxCategories];
    NewsIndexItem items[kNewsMaxIndexItems];
};

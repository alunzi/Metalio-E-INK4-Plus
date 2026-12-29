#pragma once

#include <cstdint>
#include <string>
#include <vector>

// 今日头条数据模型，对应 NAS 契约 v1（docs/20261229_01 §4）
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
    NewsImage cover;
    std::vector<NewsBlock> blocks;
};

struct NewsFeed {
    std::string date;
    std::string updated_at;
    std::vector<NewsItem> items;
};

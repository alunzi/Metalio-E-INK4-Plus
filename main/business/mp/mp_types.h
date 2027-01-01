#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "business/news/news_types.h"

// 公众号（微信读书「关注即订阅」）固件数据模型：
// - 账号列表 / 往期文章列表：固定容量 POD，整体放 PSRAM（沿用 news_types.h 的快照思路）；
// - 正文：按需从 NAS 拉取（/api/mp/articles/{id}），块类型与今日头条一致
//   （paragraph / heading / list / quote / image），复用 NewsBlock / NewsImage 渲染。

static constexpr size_t kMpMaxAccounts = 40;
static constexpr size_t kMpMaxArticles = 60;
static constexpr size_t kMpMaxBlocks = 90;   // 单篇正文块上限
static constexpr size_t kMpMaxImages = 18;   // 单篇正文图片上限

struct MpAccount {
    char mp_id[24];        // MP_WXS_<数字>
    char name[80];
    char cover_url[224];   // NAS 代理头像 /api/mp/covers/{mp_id}
    char last_title[160];  // 最近一篇标题
    uint32_t article_count;
    uint32_t last_article_at;  // unix 秒
    uint32_t last_sync_at;     // unix 秒
    uint8_t subscribed;
    uint8_t enabled;
    uint8_t reserved[2];
};

struct MpAccounts {
    uint16_t count;
    uint8_t syncing;
    uint8_t loaded;  // 已由 SD 缓存或网络成功填充
    uint32_t cooldown_until;  // 微信读书风控冷却截止 unix 秒；0 表示无冷却
    uint32_t last_sync_at;
    uint32_t reserved;
    MpAccount items[kMpMaxAccounts];
};

struct MpArticle {
    char id[128];         // reviewId: MP_WXS_xxx_WR...
    char title[160];
    char cover_url[224];  // NAS 缩略图代理 /api/mp/thumbs/{id}；空表示无封面
    uint32_t published_at;  // unix 秒
    uint32_t read_num;
    uint32_t like_num;
    uint32_t reserved;
};

struct MpArticleList {
    char mp_id[24];
    char name[80];
    uint32_t synced_at;  // 该号最近一次同步 unix 秒
    uint16_t total;      // NAS 返回的总篇数
    uint16_t count;      // 实际写入 items 的条数
    uint32_t reserved;
    MpArticle items[kMpMaxArticles];
};

struct MpContent {
    std::string id;
    std::string mp_id;
    std::string mp_name;
    std::string title;
    std::string cover_url;
    std::string source_url;
    uint32_t published_at = 0;
    std::vector<NewsBlock> blocks;
};

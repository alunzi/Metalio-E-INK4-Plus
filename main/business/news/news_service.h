#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include "news_types.h"

using NewsIndexPtr = std::shared_ptr<const NewsIndex>;

struct NewsRequestState {
    std::atomic<bool> completed{false};
    bool ok = false;
    char error[80] = {};
};

using NewsRequest = std::shared_ptr<const NewsRequestState>;

struct NewsArticleState {
    std::atomic<bool> completed{false};
    bool ok = false;
    char error[80] = {};
    char id[20] = {};
    NewsItem item;
};

using NewsArticlePtr = std::shared_ptr<NewsArticleState>;

/** @brief 当前索引只读快照（PSRAM），未加载返回空。 */
NewsIndexPtr NewsIndexSnapshot();

/** @brief 索引版本号，成功刷新或加载 SD 缓存后递增。 */
uint32_t NewsIndexRevision();

/** @brief 异步刷新今日索引 GET /api/news/edition/today/index.json；同一时刻仅一个请求。 */
NewsRequest NewsRefreshAsync();

/** @brief 是否有在途索引刷新。 */
bool NewsIsBusy();

/** @brief 开机/首次打开读取 SD 索引缓存（幂等，不覆盖已有快照）。 */
void NewsLoadCache();

/** @brief 索引按分类过滤：category_index 为 -1 表示全部，否则为 categories 下标；返回写入条数。 */
size_t NewsBuildView(const NewsIndex& index, int category_index, uint16_t* out, size_t capacity);

/** @brief 异步加载文章正文（先 SD 缓存，后网络）；替换尚未完成的旧文章请求。 */
NewsArticlePtr NewsArticleRequest(const char* id);

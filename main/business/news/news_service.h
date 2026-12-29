#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include "news_types.h"

using NewsFeedPtr = std::shared_ptr<const NewsFeed>;

struct NewsRefreshState {
    std::atomic<bool> completed{false};
    bool ok = false;
    char error[80] = {};
};

using NewsRequest = std::shared_ptr<const NewsRefreshState>;

/** @brief 只读共享快照；未加载返回空。 */
NewsFeedPtr NewsSnapshot();

/** @brief 快照版本号，内容提交后递增。 */
uint32_t NewsSnapshotRevision();

/** @brief 异步 GET /api/news/today；同一时刻仅一个请求，忙碌或启动失败返回空。 */
NewsRequest NewsRefreshAsync();

/** @brief 开机/首次打开读取 SD 缓存到共享快照（幂等，不覆盖已有快照）。 */
void NewsLoadCache();

/** @brief 是否有在途刷新。 */
bool NewsIsBusy();

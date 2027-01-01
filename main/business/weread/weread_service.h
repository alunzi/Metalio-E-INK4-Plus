#pragma once

#include <cstdint>
#include <string>
#include <vector>

// 微信读书：NAS 端（ai-gateway）负责登录态、协议、章节下载与 EPUB 打包；
// 固件只同步书架 JSON、下载现成 EPUB 到 SD，并复用本机 EPUB 阅读引擎。
// 所有接口线程安全，可在 LVGL/UI 线程或后台任务调用。

enum class WereadLoginState : int {
    kIdle = 0,
    kStarting,
    kWaiting,
    kScanned,
    kConfirmed,
    kExpired,
    kError,
};

enum class WereadTransferState : int {
    kIdle = 0,
    kPreparing,
    kDownloading,
    kPaused,
    kDone,
    kFailed,
};

struct WereadBook {
    std::string book_id;
    std::string title;
    std::string author;
    std::string cover_url;
    long long read_update_time = 0;
    uint64_t file_size = 0;
    bool local = false;  // 已下载到 SD（weread/books/<book_id>.epub）
};

struct WereadLoginSnapshot {
    WereadLoginState state = WereadLoginState::kIdle;
    std::string uid;
    std::string qr_url;
    std::string message;
    int remaining_s = 0;
};

struct WereadTransferSnapshot {
    std::string book_id;
    std::string title;
    WereadTransferState state = WereadTransferState::kIdle;
    int progress = 0;  // 0..100
    std::string message;
};

struct WereadStoreBook {
    std::string book_id;
    std::string title;
    std::string author;
    std::string category;
    std::string intro;
    int rating = 0;          // 微信读书推荐值（0..1000）
    int rating_count = 0;
    int reading_count = 0;
    bool in_shelf = false;
    bool free = false;
    bool soldout = false;
    double price = 0.0;
};

struct WereadStoreChannel {
    std::string id;
    std::string title;
    std::string short_title;
};

struct WereadStoreSnapshot {
    bool loading = false;
    bool loaded = false;
    std::string error;
    std::string mode;  // "list" | "search"
    std::string channel;
    std::string keyword;
    int next_max_index = 0;
    bool has_more = false;
    std::vector<WereadStoreBook> books;
};

struct WereadStatusSnapshot {
    bool loaded = false;      // 本地 shelf.json 已加载
    bool logged_in = false;   // NAS 会话有效
    bool syncing = false;
    bool synced = false;      // 至少完成过一次同步请求（成功/401/失败）
    std::string error;        // 最近一次同步/连接错误（可空）
    int shelf_count = 0;
    long long synced_at = 0;
};

/** @brief 首次调用时从 SD 读取 shelf.json 缓存 */
void WereadEnsureLoaded();

/** @brief 书架快照（本地下载状态按文件是否存在实时计算） */
std::vector<WereadBook> WereadBooksSnapshot();

WereadStatusSnapshot WereadStatusSnapshotGet();
WereadLoginSnapshot WereadLoginSnapshotGet();
WereadTransferSnapshot WereadTransferSnapshotGet();

/** @brief 本地缓存路径 weread/books/<book_id>.epub */
std::string WereadLocalPath(const std::string& book_id);
bool WereadIsLocal(const std::string& book_id);

/** @brief 由 weread/books/<book_id>.epub 绝对路径查书架书名/作者；命中且书名非空返回 true */
bool WereadShelfMetaForPath(const std::string& path, std::string& title, std::string& author);

/** @brief SD 上的微信读书封面缓存文件路径（NAS cover 接口落盘，可能不存在） */
std::string WereadCoverPath(const std::string& book_id);

/** @brief 封面缓存代次：后台补齐封面后递增，UI 据此刷新 */
uint32_t WereadCoverRevision();

/** @brief 单张封面落盘代次：每缓存一张封面递增，用于书城逐张填充 */
uint32_t WereadCoverDoneRevision();

/** @brief 后台同步书架；refresh_remote=true 时带 refresh=1 强制 NAS 拉最新 */
void WereadRefreshShelfAsync(bool refresh_remote);

/** @brief 自动同步：未加载/超过 TTL/刚登录时触发，不阻塞 UI */
void WereadAutoSyncIfStale();

/** @brief 开始扫码登录（生成二维码并轮询状态），结果通过 LoginSnapshot 读取 */
void WereadLoginStartAsync();
void WereadLoginCancel();

/** @brief 请求 NAS 准备并下载 EPUB 到 SD（单任务，串行；已暂停的书会从断点继续） */
bool WereadStartDownloadAsync(const std::string& book_id);

/** @brief 暂停当前传输：NAS 在章节边界暂停并保留断点；固件下载阶段取消后继续时重拉 */
bool WereadPauseDownload();

/** @brief 删除 SD 本地 EPUB 缓存（保留阅读进度记录） */
bool WereadDeleteLocal(const std::string& book_id);

/** @brief 清理已结束的传输状态（Done/Failed） */
void WereadClearTransfer();

// ---------------------------------------------------------------- 书城（浏览）
/** @brief 拉取书城频道（顶部胶囊 / 榜单 / 分类），结果由各 Snapshot 读取 */
void WereadStoreLoadChannelsAsync();
std::vector<WereadStoreChannel> WereadStoreChannelsSnapshot();
std::vector<WereadStoreChannel> WereadStoreRankingsSnapshot();
std::vector<WereadStoreChannel> WereadStoreCategoriesSnapshot();
uint32_t WereadStoreChannelsRevision();

/** @brief 加载/追加频道列表；append=true 时按 next_max_index 加载下一页 */
void WereadStoreLoadAsync(const std::string& channel, bool append);
/** @brief 搜索书城 */
void WereadStoreSearchAsync(const std::string& keyword);
WereadStoreSnapshot WereadStoreSnapshotGet();
uint32_t WereadStoreRevision();
/** @brief 为当前书城列表补齐封面缓存（后台下载到 weread/covers） */
void WereadStoreFetchCoversAsync();

/** @brief 热门搜索词（NAS 代理官方热搜，失败时使用 NAS 兜底词） */
void WereadStoreLoadHotAsync();
std::vector<std::string> WereadStoreHotWordsSnapshot();
uint32_t WereadStoreHotRevision();

/** @brief 加入微信读书书架（成功后本地书架与书城 in_shelf 同步更新） */
struct WereadShelfAddSnapshot {
    std::string book_id;
    bool busy = false;
    bool ok = false;
    bool failed = false;
    std::string error;
};
void WereadStoreAddToShelfAsync(const std::string& book_id);
WereadShelfAddSnapshot WereadShelfAddSnapshotGet();
uint32_t WereadShelfAddRevision();
void WereadStoreClearShelfAdd();

/** @brief 手机扫码搜索：向 NAS 申请短时二维码链接 */
struct WereadPhoneQrSnapshot {
    bool loading = false;
    bool ok = false;
    std::string url;
    std::string error;
};
void WereadStoreRequestPhoneQrAsync();
WereadPhoneQrSnapshot WereadStorePhoneQrSnapshotGet();
uint32_t WereadStorePhoneQrRevision();

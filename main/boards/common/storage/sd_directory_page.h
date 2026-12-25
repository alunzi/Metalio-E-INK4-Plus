#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include <dirent.h>
#include "infra/storage/storage_error.h"

// 页面模块静态持有；目录页按内存预算缓存，计数不打开文件内容。
class SdDirectoryPage {
public:
    using Filter = bool (*)(const char* path, bool directory);
    enum class EntryPolicy {
        Default,
        FileManager, // 包含隐藏条目和目录，过滤器也决定是否进入子目录
        SinglePage, // 仅枚举指定页，使用默认条目规则，不预取或统计总数
    };
    struct Entry {
        std::string path;           // 当前页条目的绝对路径
        bool directory = false;     // 目录由文件系统类型字段识别
        bool prefetch = false;      // 后台相邻页预取，可按需准备缩略图
        size_t bytes = 0;           // 当前页文件大小
        int64_t mtime = 0;          // 当前页修改时间
        StorageError error;          // 条目属性读取降级，不使整个目录页失败
        int metric = 0;             // 当前页字体字号等展示属性
        std::string title;          // 当前页附加标题
    };
    struct Result {
        int page = 0;                // 实际页码
        bool ok = false;             // 目录读取成功
        StorageError error;           // 首次失败原因，随异步结果交付
        bool more = false;           // 当前页后仍有条目
        std::vector<Entry> entries;  // 当前页条目
    };

    /**
     * @brief 按页请求目录条目，后续 Poll 推进后台任务
     * @param name_query 文件名关键词，英文字母忽略大小写；空值不筛选
     * @param recursive 是否递归访问子目录，默认仅列出指定根目录
     * @param locate_path 非空时先按文件名定位所在页；未找到时使用传入页码
     * @param policy 条目筛选和后续预取策略
     */
    void Request(std::vector<std::string> roots, Filter filter, int page, int size, bool refresh = false,
                 void (*enrich)(Entry&) = nullptr, bool names_only = false,
                 const std::string& name_query = {}, bool recursive = false, const std::string& locate_path = {},
                 EntryPolicy policy = EntryPolicy::Default);

    /** @brief 推进请求并接收当前页结果；若尚无结果，awaiting_result 可用于检测请求是否仍有效 */
    bool Poll(Result& result, bool* awaiting_result = nullptr);

    /** @brief 取消请求并释放空闲目录句柄，在途任务逐项退出 */
    void Cancel();

    /** @brief 返回已知页数；计数未完成时包含已发现的下一页 */
    int Pages() const;

    /** @brief 查询总数是否已完整计得 */
    bool Counted() const {
        return total_.load() >= 0;
    }

    /** @brief 当前请求已计得的总条目数；未完成计数时返回负值 */
    int Total() const {
        return total_.load();
    }

    /** @brief 查询当前工作批次是否已取消，供预取解码检查 */
    bool Cancelled() const;

    /** @brief 查询指定页是否已缓存；仅由界面线程调用 */
    bool Cached(int page);

    /** @brief 复制已缓存的目录页，不触发磁盘访问；用于相邻页缩略图预取 */
    bool RecallPage(int page, Result& result);

private:
    struct CachedPage {
        Result result;      // 不持有控件和图片像素
        size_t bytes = 0;   // 目录页内存估算
        uint64_t used = 0;  // 最近使用次序
    };
    struct ScanConfig {
        std::vector<std::string> roots;
        Filter filter = nullptr;
        std::string name_query;
        bool recursive = false;
        EntryPolicy policy = EntryPolicy::Default;
    };
    static void ReclaimCaches(void*);
    std::atomic<bool> reclaim_pending_{false}; // 回收不改变正在请求的目录页
    void Remember(const Result& result, uint32_t reclaim_generation);
    bool Recall(int page, Result& result);
    static void Worker(void* arg);
    static void CountWorker(void* arg);
    bool Cancelled(bool counting) const;
    bool MatchesName(const ScanConfig& config, const char* path, bool directory) const;
    bool Next(const ScanConfig& config, Entry& entry, StorageError& error);
    bool NextDirectoryEntry(const ScanConfig& config, bool counting, Entry& entry, StorageError& error);
    void LocatePage(const ScanConfig& config, const std::string& path, int size, int& page, StorageError& error);
    void Close();
    void CloseCount();
    void Run(unsigned generation);
    void RunCount(unsigned count_generation);
    std::mutex mutex_;                       // 保护 UI 请求、结果及目录页缓存
    std::atomic<unsigned> generation_{0};    // 翻页、刷新或取消时作废在途批次
    std::atomic<unsigned> count_generation_{0}; // 目录内容或过滤变化时作废计数任务
    std::atomic<bool> busy_{false};          // 当前是否存在目录页工作任务
    std::atomic<bool> count_busy_{false};    // 当前是否存在独立计数任务
    std::atomic<int> total_{-1};             // 有效条目总数，负值表示尚未完成计数
    std::atomic<int> known_pages_{1};        // 计数完成前已确认的页数下界
    bool pending_ = false;                   // 最近请求尚未交给页工作任务
    bool count_pending_ = false;             // 需要启动独立计数任务
    bool ready_ = false;                     // 当前请求结果可由 UI 领取
    std::vector<std::string> roots_;         // 按枚举顺序访问的根目录
    std::string name_query_;                 // 请求的文件名关键词，空值不过滤
    std::string locate_path_;                // 本次请求优先定位的文件，后台仅扫描名称
    Filter filter_ = nullptr;                // 最近请求的条目过滤器
    void (*enrich_)(Entry&) = nullptr;       // 可选展示属性读取，仅在非名称模式执行
    int page_ = 0;                           // 最近请求的零起始页码
    std::atomic<int> size_{1};               // 每页最多条目数，至少为一
    Result result_;                          // 待 UI 领取的当前页结果
    std::vector<CachedPage> cache_;          // 有内存上限的目录页缓存
    uint64_t cache_used_ = 0;                // 缓存访问序号，用于淘汰最久未使用页
    ScanConfig cursor_config_;               // 页工作任务持有的配置快照
    ScanConfig count_config_;                // 独立计数任务持有的配置快照
    DIR* cursor_ = nullptr;                  // 仅页工作任务访问；空闲取消时在 mutex_ 内关闭
    size_t root_ = 0;                        // 当前枚举根目录的下标
    size_t position_ = 0;                    // 下一个有效条目的序号
    DIR* count_cursor_ = nullptr;            // 仅独立计数任务访问
    size_t count_root_ = 0;                  // 正在计数的根目录
    int count_so_far_ = 0;                   // 已计得的有效条目数
    bool recursive_ = false;                // 仅按请求递归枚举子目录
    EntryPolicy policy_ = EntryPolicy::Default;        // 最近请求的条目规则
    std::string cursor_path_;              // 当前目录路径，不保存完整目录树
    std::string count_path_;               // 独立计数目录路径
    std::vector<long> cursor_parents_;     // 父目录位置，进入子目录前关闭父句柄
    std::vector<long> count_parents_;      // 计数用父目录位置
    bool names_only_ = false;                // 名称页不读取 stat 或附加元数据
    bool reset_ = true;                      // 工作批次开始时重置目录游标
    std::atomic<unsigned> visited_{0};       // 限制连续目录枚举批次
    unsigned active_generation_ = 0;         // 页工作任务的取消代次
    unsigned active_count_generation_ = 0;   // 独立计数任务的取消代次
};

/** @brief 待机或介质切换前取消所有目录分页并释放句柄 */
void SdCancelDirectoryPages();

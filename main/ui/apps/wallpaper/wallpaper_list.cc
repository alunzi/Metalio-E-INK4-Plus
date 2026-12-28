#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>
#include <esp_log.h>
#include <esp_timer.h>
#include <lvgl.h>
#include "sysmgmt/tasks/task_executor.h"
#include "assets/lang_config.h"
#include "assets/lang_reader.h"
#include "assets/lang_reading.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "boards/common/storage/sd_access.h"
#include "boards/common/storage/sd_directory_page.h"
#include "infra/storage/sd_paths.h"
#include "infra/diagnostics/firmware_memory.h"
#include "business/cloud/wallpaper_cloud_library.h"
#include "business/reader/book_reader_prefs.h"
#include "business/reader/list_thumbnail_cache.h"
#include "business/reader/reader.h"
#include "business/wallpaper/wallpaper_active.h"
#include "ui/apps/wallpaper/wallpaper_list.h"
#include "ui/apps/wallpaper/wallpaper_multi.h"
#include "ui/apps/wallpaper/wallpaper_screen_priv.h"
#include "ui/apps/wallpaper/wallpaper_ui_helpers.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/storage_error_text.h"
#include "ui/common/widgets/reading_assets.h"

static SdDirectoryPage s_wallpaper_directory;
static lv_timer_t* s_wallpaper_directory_timer = nullptr;
static std::string s_requested_dir;
static int s_requested_page = -1;
static std::atomic<int> s_thumb_width{0}, s_thumb_height{0};

// 非当前页快照：翻页时整页内容（目录条目 + 缩略图）从这里复用，不再清空重建后重新取图。
static constexpr int kPageSnapshotLimit = 2;
static constexpr uint32_t kInvalidRevision = UINT32_MAX;

struct WallpaperPageSnapshot {
    int page = -1;
    uint64_t used = 0;
    std::vector<FileEntry> files;
    std::vector<std::unique_ptr<RasterImage>> thumbs;
};

static std::vector<WallpaperPageSnapshot> s_page_snapshots;
static uint64_t s_snapshot_used = 0;
static uint32_t s_snapshot_revision = kInvalidRevision;
static uint32_t s_view_revision = kInvalidRevision;  // 当前视图对应的壁纸库版本
static std::atomic<bool> s_warm_busy{false};

// 壁纸库版本变化（保存/删除）后页快照与当前视图都作废，页码归属可能已经改变。
static void CheckPageSnapshots() {
    const uint32_t revision = WallpaperRevision();
    if (s_snapshot_revision != revision) {
        s_snapshot_revision = revision;
        s_page_snapshots.clear();
        s_snapshot_used = 0;
    }
    if (s_view_revision != revision) {
        auto& list = Wallpaper_State().list;
        list.files.clear();
        list.thumbs.clear();
        list.loaded_page = -1;
        s_view_revision = revision;
    }
}

static WallpaperPageSnapshot* FindPageSnapshot(int page) {
    for (auto& snapshot : s_page_snapshots) {
        if (snapshot.page == page) {
            return &snapshot;
        }
    }
    return nullptr;
}

static void TrimPageSnapshots(int protected_page) {
    while (static_cast<int>(s_page_snapshots.size()) > kPageSnapshotLimit) {
        auto oldest = s_page_snapshots.end();
        for (auto it = s_page_snapshots.begin(); it != s_page_snapshots.end(); ++it) {
            if (it->page == protected_page) {
                continue;
            }
            if (oldest == s_page_snapshots.end() || it->used < oldest->used) {
                oldest = it;
            }
        }
        if (oldest == s_page_snapshots.end()) {
            break;
        }
        s_page_snapshots.erase(oldest);
    }
}

// 网格尺寸随主题或方向变化后，不贴合的旧缩略图丢弃，由后续补图重新生成。
static void DropMisfitThumbs(std::vector<FileEntry>& files, std::vector<std::unique_ptr<RasterImage>>& thumbs) {
    if (thumbs.size() != files.size()) {
        thumbs.resize(files.size());
    }
    const auto& list = Wallpaper_State().list;
    const int decode_w = FrameInner(list.grid_cell_w, kGridFrameBorder);
    const int decode_h = FrameInner(list.grid_cover_h, kGridFrameBorder);
    if (decode_w <= 0 || decode_h <= 0) {
        return;
    }
    for (auto& thumb : thumbs) {
        if (thumb && !thumb->empty() && !(thumb->width <= decode_w && thumb->height <= decode_h &&
                                          (thumb->width == decode_w || thumb->height == decode_h))) {
            thumb.reset();
        }
    }
}

// 当前视图存回所属页快照，供回翻页直接复用；protected_page 本轮即将切换到，不参与淘汰。
static void StoreCurrentPageSnapshot(int protected_page = -1) {
    auto& list = Wallpaper_State().list;
    if (list.loaded_page < 0 || list.failed || list.files.empty()) {
        return;
    }
    WallpaperPageSnapshot* snapshot = FindPageSnapshot(list.loaded_page);
    if (snapshot == nullptr) {
        s_page_snapshots.emplace_back();
        snapshot = &s_page_snapshots.back();
        snapshot->page = list.loaded_page;
    }
    snapshot->used = ++s_snapshot_used;
    snapshot->files = std::move(list.files);
    snapshot->thumbs = std::move(list.thumbs);
    list.files.clear();
    list.thumbs.clear();
    list.loaded_page = -1;
    TrimPageSnapshots(protected_page);
}

// 把快照内容移到当前页视图；调用前须确认该页快照存在。
static bool AdoptPageSnapshot(int page) {
    for (size_t i = 0; i < s_page_snapshots.size(); ++i) {
        if (s_page_snapshots[i].page != page) {
            continue;
        }
        auto& snapshot = s_page_snapshots[i];
        auto& list = Wallpaper_State().list;
        list.files = std::move(snapshot.files);
        list.thumbs = std::move(snapshot.thumbs);
        s_page_snapshots.erase(s_page_snapshots.begin() + static_cast<ptrdiff_t>(i));
        DropMisfitThumbs(list.files, list.thumbs);
        list.loaded_page = page;
        list.failed = false;
        list.error = {};
        s_view_revision = s_snapshot_revision;
        return true;
    }
    return false;
}

// 翻页命中目标页快照：先把旧页存回快照，再切到目标页。
static bool TryAdoptPageSnapshot(int page) {
    CheckPageSnapshots();
    if (FindPageSnapshot(page) == nullptr) {
        return false;
    }
    StoreCurrentPageSnapshot(page);
    return AdoptPageSnapshot(page);
}

// 回到指定页：优先恢复快照；旧视图先入快照。无可用快照时清空视图等待目录结果。
static void RestorePageSnapshotView(int page) {
    CheckPageSnapshots();
    const bool has_snapshot = FindPageSnapshot(page) != nullptr;
    StoreCurrentPageSnapshot(has_snapshot ? page : -1);
    if (has_snapshot && AdoptPageSnapshot(page)) {
        return;
    }
    auto& list = Wallpaper_State().list;
    list.files.clear();
    list.thumbs.clear();
    list.loaded_page = -1;
    s_view_revision = s_snapshot_revision;
}

static void InvalidateWallpaperPageBar() {
    const auto& state = Wallpaper_State();
    if (!state.ui.list_body || !lv_obj_is_valid(state.ui.list_body)) {
        return;
    }
    lv_area_t area;
    lv_obj_get_coords(state.ui.list_body, &area);
    lv_area_t strip{area.x2 - 16, area.y1, area.x2, area.y2};
    lv_obj_invalidate_area(state.ui.list_body, &strip);
}

// 右侧页边 4px 圆头竖条页码，替代底部页码文本与翻页箭头（不随滚动条自动隐藏）。
static void DrawWallpaperPageBar(lv_event_t* event) {
    const auto& state = Wallpaper_State();
    if (!state.sd_ready || state.list.failed) {
        return;
    }
    const int pages = Wallpaper_ListPageCount();
    if (pages <= 1) {
        return;
    }
    auto* list_body = static_cast<lv_obj_t*>(lv_event_get_current_target_obj(event));
    lv_obj_t* host = state.ui.list_host;
    if (!host || !lv_obj_is_valid(host)) {
        return;
    }
    lv_area_t body_area;
    lv_obj_get_coords(list_body, &body_area);
    lv_area_t host_area;
    lv_obj_get_coords(host, &host_area);
    constexpr int inset = 6;
    const int track = lv_area_get_height(&host_area) - 2 * inset;
    if (track <= 0) {
        return;
    }
    const int page = std::clamp(state.list.list_page, 0, pages - 1);
    // 整屏九宫格高度远大于阅读设置卡片，按页数比例会拉成长线，这里限制滑块长度范围。
    const int max_length = std::min<int>(track, UiSy(96));
    const int min_length = std::min<int>(max_length, UiSy(24));
    const int length = std::clamp(track / pages, min_length, max_length);
    lv_area_t bar;
    bar.y1 = host_area.y1 + inset + (track - length) * page / (pages - 1);
    bar.y2 = bar.y1 + length - 1;
    bar.x2 = body_area.x2 - 10;
    bar.x1 = bar.x2 - 3;
    lv_draw_rect_dsc_t draw;
    lv_draw_rect_dsc_init(&draw);
    draw.bg_color = UiColorForeground();
    draw.bg_opa = LV_OPA_COVER;
    draw.radius = 2;
    lv_draw_rect(lv_event_get_layer(event), &draw, &bar);
}

static bool RefreshWallpaperPageNumber() {
    const auto& state = Wallpaper_State();
    const bool available = state.sd_ready && !state.list.failed;
    const bool counted = !available || s_wallpaper_directory.Counted();
    InvalidateWallpaperPageBar();
    return counted;
}

static bool WallpaperDirectoryFilter(const char* name, bool directory) {
    const char* relative = name + std::strlen(SD_PATH_WALLPAPER) + 1;
    return !directory && SdIsValidFileName(relative) && IsListableFile(relative);
}

static void WallpaperDirectoryMetadata(SdDirectoryPage::Entry& entry) {
    std::string name, original = entry.path.substr(entry.path.find_last_of('/') + 1);
    ReadWallpaperMeta(entry.path.c_str(), name, original);
    entry.title = FormatWallpaperItemTitle(name, original);
    const int width = s_thumb_width.load(), height = s_thumb_height.load();
    if (!entry.prefetch || width <= 0 || height <= 0 || s_wallpaper_directory.Cancelled()) {
        return;
    }
    FirmwarePrefetchScope prefetch(size_t(width) * height * 2 + 256 * 1024);
    if (!prefetch.Valid()) {
        return;
    }
    RasterImage image;
    if (GetListThumbnail(entry.path.c_str(), width, height, entry.bytes, entry.mtime, image)) {
        return;
    }
    auto cancelled = [](void*) { return s_wallpaper_directory.Cancelled(); };
    if (DecodeImageFileToL8(entry.path.c_str(), width, height, image, cancelled, nullptr) && !cancelled(nullptr) &&
        prefetch.Valid()) {
        CacheListThumbnail(entry.path.c_str(), width, height, entry.bytes, entry.mtime, image);
    }
}

static bool SameDirectoryEntries(const std::vector<FileEntry>& a, const std::vector<FileEntry>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].size_bytes != b[i].size_bytes || a[i].mtime != b[i].mtime ||
            std::strcmp(a[i].path, b[i].path) != 0 || std::strcmp(a[i].title, b[i].title) != 0) {
            return false;
        }
    }
    return true;
}

// 重建目录页时按文件版本复用旧缩略图，避免整页退回加载态；网格尺寸变化导致不贴合则丢弃重解。
static void CarryThumbnails(const std::vector<FileEntry>& old_files,
                            std::vector<std::unique_ptr<RasterImage>>& old_thumbs,
                            const std::vector<FileEntry>& new_files,
                            std::vector<std::unique_ptr<RasterImage>>& new_thumbs) {
    const auto& list = Wallpaper_State().list;
    const int decode_w = FrameInner(list.grid_cell_w, kGridFrameBorder);
    const int decode_h = FrameInner(list.grid_cover_h, kGridFrameBorder);
    new_thumbs.resize(new_files.size());
    if (decode_w <= 0 || decode_h <= 0) {
        return;
    }
    for (size_t i = 0; i < new_files.size(); ++i) {
        const auto& file = new_files[i];
        for (size_t j = 0; j < old_files.size() && j < old_thumbs.size(); ++j) {
            if (!old_thumbs[j] || old_thumbs[j]->empty() || old_files[j].size_bytes != file.size_bytes ||
                old_files[j].mtime != file.mtime || std::strcmp(old_files[j].path, file.path) != 0) {
                continue;
            }
            const auto& img = *old_thumbs[j];
            // 适配后至少一边贴到请求边界，说明旧图与当前网格尺寸一致。
            if (img.width <= decode_w && img.height <= decode_h &&
                (img.width == decode_w || img.height == decode_h)) {
                new_thumbs[i] = std::move(old_thumbs[j]);
            }
            break;
        }
    }
}

// 新页缺失的缩略图再从其它页快照按文件版本匹配，跨页也能复用同一张图。
static void CarryThumbnailsFromSnapshots(const std::vector<FileEntry>& files,
                                         std::vector<std::unique_ptr<RasterImage>>& thumbs) {
    if (thumbs.size() != files.size()) {
        thumbs.resize(files.size());
    }
    const auto& list = Wallpaper_State().list;
    const int decode_w = FrameInner(list.grid_cell_w, kGridFrameBorder);
    const int decode_h = FrameInner(list.grid_cover_h, kGridFrameBorder);
    if (decode_w <= 0 || decode_h <= 0) {
        return;
    }
    for (size_t i = 0; i < files.size(); ++i) {
        if (thumbs[i] != nullptr) {
            continue;
        }
        const auto& file = files[i];
        for (auto& snapshot : s_page_snapshots) {
            bool matched = false;
            for (size_t j = 0; j < snapshot.files.size() && j < snapshot.thumbs.size(); ++j) {
                const auto& old = snapshot.files[j];
                if (!snapshot.thumbs[j] || snapshot.thumbs[j]->empty() || old.size_bytes != file.size_bytes ||
                    old.mtime != file.mtime || std::strcmp(old.path, file.path) != 0) {
                    continue;
                }
                matched = true;
                const auto& img = *snapshot.thumbs[j];
                if (img.width <= decode_w && img.height <= decode_h &&
                    (img.width == decode_w || img.height == decode_h)) {
                    thumbs[i] = std::move(snapshot.thumbs[j]);
                }
                break;
            }
            if (matched) {
                break;
            }
        }
    }
}

// 预取进内存 LRU 的缩略图同步复制进当前页，翻页首帧直接带图，不再先画占位再补图。
static void FillThumbsFromMemory(const std::vector<FileEntry>& files,
                                 std::vector<std::unique_ptr<RasterImage>>& thumbs) {
    const auto& list = Wallpaper_State().list;
    const int decode_w = FrameInner(list.grid_cell_w, kGridFrameBorder);
    const int decode_h = FrameInner(list.grid_cover_h, kGridFrameBorder);
    if (decode_w <= 0 || decode_h <= 0 || thumbs.size() != files.size()) {
        return;
    }
    for (size_t i = 0; i < files.size(); ++i) {
        if (thumbs[i] != nullptr) {
            continue;
        }
        RasterImage image;
        if (PeekListThumbnail(files[i].path, decode_w, decode_h, files[i].size_bytes, files[i].mtime, image)) {
            thumbs[i] = std::make_unique<RasterImage>(std::move(image));
        }
    }
}

static void WallpaperDirectoryTick(lv_timer_t*) {
    auto& st = Wallpaper_State();
    if (!st.screen_alive || SdAccessIsQuiescing()) {
        CancelWallpaperDirectory();
        return;
    }
    SdDirectoryPage::Result result;
    const bool received = s_wallpaper_directory.Poll(result);
    if (!received && st.list.loading && !st.list.loading_shown &&
        esp_timer_get_time() - st.list.requested_us >= 180000) {
        st.list.loading_shown = true;
        RebuildListPage();
    }
    if (received) {
        if (result.page != st.list.list_page) {
            if (!st.list.loading && !st.list.refreshing && s_wallpaper_directory_timer) {
                lv_timer_del(s_wallpaper_directory_timer);
                s_wallpaper_directory_timer = nullptr;
            }
            return;
        }
        std::vector<FileEntry> new_files;
        new_files.reserve(result.entries.size());
        for (const auto& item : result.entries) {
            if (item.path.size() >= sizeof(FileEntry::path)) {
                continue;
            }
            FileEntry entry;
            const std::string relative = item.path.substr(std::strlen(SD_PATH_WALLPAPER) + 1);
            if (relative.size() >= sizeof(entry.name)) {
                continue;
            }
            std::snprintf(entry.name, sizeof(entry.name), "%s", relative.c_str());
            std::snprintf(entry.path, sizeof(entry.path), "%s", item.path.c_str());
            const std::string& title = item.title;
            const size_t length = SdUtf8PrefixLength(title.c_str(), sizeof(entry.title) - 1);
            std::memcpy(entry.title, title.c_str(), length);
            entry.title[length] = '\0';
            entry.size_bytes = item.bytes;
            entry.mtime = item.mtime;
            new_files.push_back(entry);
        }
        CheckPageSnapshots();
        const bool same_page = st.list.loaded_page == result.page && !st.list.files.empty();
        if (result.ok && same_page && SameDirectoryEntries(st.list.files, new_files)) {
            // 目录未变化：保留当前页面与缩略图，不再重建控件造成二次刷屏。
            st.list.loading = false;
            st.list.refreshing = false;
            st.list.failed = false;
            st.list.error = {};
            if (st.mode == UiMode::kList && RefreshWallpaperPageNumber() && s_wallpaper_directory_timer) {
                lv_timer_del(s_wallpaper_directory_timer);
                s_wallpaper_directory_timer = nullptr;
            }
            return;
        }
        CancelThumbFill();
        // 旧控件在 RebuildListPage 内按当前页内容替换或整页清理，不提前清空网格以便复用格子。
        std::vector<FileEntry> old_files;
        std::vector<std::unique_ptr<RasterImage>> old_thumbs;
        if (same_page) {
            // 同页刷新且目录变化：保留旧图按文件版本复用，其它页快照因页码归属可能已变而作废。
            old_files = std::move(st.list.files);
            old_thumbs = std::move(st.list.thumbs);
            s_page_snapshots.clear();
        } else if (st.list.loaded_page >= 0) {
            // 翻页后结果到达：翻页前那页先存回快照，供回翻直接复用。
            StoreCurrentPageSnapshot();
        }
        st.list.loaded_page = -1;
        st.list.files.clear();
        st.list.thumbs.clear();
        st.list.loading = false;
        st.list.refreshing = false;
        st.list.failed = !result.ok;
        st.list.error = result.error;
        if (result.ok) {
            st.list.files = std::move(new_files);
            st.list.thumbs.resize(st.list.files.size());
            CarryThumbnails(old_files, old_thumbs, st.list.files, st.list.thumbs);
            CarryThumbnailsFromSnapshots(st.list.files, st.list.thumbs);
            DropMisfitThumbs(st.list.files, st.list.thumbs);
            FillThumbsFromMemory(st.list.files, st.list.thumbs);
            st.list.loaded_page = result.page;
        }
        s_view_revision = s_snapshot_revision;
        RebuildListPage();
        if (!result.ok) {
            CancelWallpaperDirectory();
            return;
        }
    }
    // 停止轮询与页码显示采用同一次计数快照，避免计数刚好完成时仍显示省略号。
    if (!st.list.loading && !st.list.refreshing && st.mode == UiMode::kList && RefreshWallpaperPageNumber() &&
        s_wallpaper_directory_timer) {
        lv_timer_del(s_wallpaper_directory_timer);
        s_wallpaper_directory_timer = nullptr;
    }
}

static void RequestWallpaperDirectory(bool refresh, bool keep_page = false) {
    auto& st = Wallpaper_State();
    s_requested_dir = SD_PATH_WALLPAPER;
    s_requested_page = st.list.list_page;
    st.list.loading_shown = false;
    st.list.requested_us = esp_timer_get_time();
    s_thumb_width.store(FrameInner(st.list.grid_cell_w, kGridFrameBorder));
    s_thumb_height.store(FrameInner(st.list.grid_cover_h, kGridFrameBorder));
    // 有可用的当前页缓存时保留画面，后台刷新目录；否则阻塞等待并显示加载中。
    const bool keep_page_now = keep_page && !st.list.files.empty() && !st.list.failed;
    st.list.loading = !keep_page_now;
    st.list.refreshing = keep_page_now;
    st.list.failed = false;
    if (st.mode == UiMode::kList) {
        st.lifecycle.CancelDetails();
    }
    CancelThumbFill();
    s_wallpaper_directory.Request({s_requested_dir}, WallpaperDirectoryFilter, s_requested_page, st.list.list_per_page,
                                  refresh, WallpaperDirectoryMetadata);
    if (!s_wallpaper_directory_timer) {
        s_wallpaper_directory_timer = lv_timer_create(WallpaperDirectoryTick, 100, nullptr);
    }
    if (!s_wallpaper_directory_timer) {
        st.list.loading = false;
        st.list.refreshing = false;
        st.list.failed = true;
        ESP_LOGE(TAG, "wallpaper directory timer creation failed");
    }
}

static lv_obj_t* FindCell(int index) {
    const auto& ui = Wallpaper_State().ui;
    if (!ui.list_host || ui.list_empty || index < 0 || !lv_obj_is_valid(ui.list_host)) {
        return nullptr;
    }
    // 每页网格严格按当前目录页的文件顺序创建，提示文字不属于网格。
    return lv_obj_get_child(ui.list_host, index);
}

static void StripCellThumb(lv_obj_t* cell) {
    uint32_t i = 0;
    while (i < lv_obj_get_child_count(cell)) {
        lv_obj_t* child = lv_obj_get_child(cell, i);
        if (child != nullptr &&
            (lv_obj_check_type(child, &lv_image_class) || lv_obj_check_type(child, &lv_label_class))) {
            lv_obj_delete(child);
            continue;
        }
        ++i;
    }
}

static void ShowCellStatus(lv_obj_t* cell, const char* text) {
    lv_obj_t* lbl = lv_label_create(cell);
    lv_label_set_text(lbl, text);
    // 布局前单元格尺寸尚未确定，使用网格宽度计算可用区域，避免负宽裁切。
    lv_obj_set_width(lbl, FrameInner(Wallpaper_State().list.grid_cell_w, kGridFrameBorder));
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(lbl, Wallpaper_UiFont(), 0);
    lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(lbl);
    lv_obj_move_to_index(lbl, 0);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
}

static void PaintWallpaperList() {
    RebuildListPage();
    Wallpaper_RequestPageRefresh();
}

static lv_obj_t* CreateWallpaperTips(lv_obj_t* cell, int index) {
    const auto& state = Wallpaper_State();
    const char* name = state.list.files[index].name;
    const bool shutdown = state.shutdown_name == name;
    const bool standby = state.standby_name == name;
    const bool reading = state.reading_name == name;
    if (!shutdown && !standby && !reading) {
        return nullptr;
    }
    auto* tips = lv_obj_create(cell);
    lv_obj_remove_style_all(tips);
    lv_obj_set_size(tips, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_align(tips, LV_ALIGN_TOP_RIGHT, -4, 4);
    lv_obj_set_flex_flow(tips, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tips, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(tips, 4, 0);
    lv_obj_clear_flag(tips, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_DisableScroll(tips);
    if (shutdown) {
        DrawPowerTipIcon(tips);
    }
    if (standby) {
        DrawMoonTipIcon(tips);
    }
    if (reading) {
        DrawBookTipIcon(tips);
    }
    return tips;
}

static void UpdateWallpaperCell(lv_obj_t* cell, int index, bool refresh_tips) {
    const auto& state = Wallpaper_State();
    const bool multi = state.list.multi;
    auto* check = static_cast<lv_obj_t*>(lv_obj_get_user_data(cell));
    if (!refresh_tips && multi == (check != nullptr)) {
        if (check) {
            ScreenSetSelectionCheckMark(check, Wallpaper_UiFont(), WpItemSelected(index));
        }
        return;
    }

    // 缩略图和加载提示会异步替换，仅查找与勾选框同级的角标容器。
    auto* tips = lv_obj_get_child_by_type(cell, 0, &lv_obj_class);
    if (check && tips == check) {
        tips = lv_obj_get_child_by_type(cell, 1, &lv_obj_class);
    }
    if (refresh_tips) {
        if (tips) {
            lv_obj_delete(tips);
        }
        tips = CreateWallpaperTips(cell, index);
    }
    if (tips) {
        lv_obj_set_flag(tips, LV_OBJ_FLAG_HIDDEN, multi);
    }
    if (multi && !check) {
        check = ScreenCreateSelectionCheckbox(cell, kWpCheckSize, Wallpaper_UiFont(), WpItemSelected(index));
        lv_obj_set_style_border_width(check, kGridFrameBorder, 0);
        if (state.ui.manage_button) {
            lv_obj_set_style_radius(check, LV_RADIUS_CIRCLE, 0);
        }
        lv_obj_align(check, LV_ALIGN_TOP_RIGHT, -4, 4);
        lv_obj_set_user_data(cell, check);
    } else if (!multi && check) {
        lv_obj_set_user_data(cell, nullptr);
        lv_obj_delete(check);
    }
}

void RefreshWallpaperOverlays(bool refresh_tips) {
    const auto& state = Wallpaper_State();
    if (!state.screen_alive || state.mode != UiMode::kList) {
        return;
    }
    for (int i = 0; i < static_cast<int>(state.list.files.size()); ++i) {
        auto* cell = FindCell(i);
        if (!cell) {
            break;
        }
        UpdateWallpaperCell(cell, i, refresh_tips);
    }
}

void RefreshActiveName() {
    auto& state = Wallpaper_State();
    auto shutdown = Wallpaper_GetActiveFilename();
    auto standby = Wallpaper_GetStandbyFilename();
    std::string reading;
    try {
        // 切回纯色阅读背景时仍会保留上次选择的壁纸文件名。
        if (BookReaderPrefsBackground() == 3) {
            reading = Wallpaper_GetReadingFilename();
        }
    } catch (const std::bad_alloc&) {
        ESP_LOGW(TAG, "reading wallpaper selection lookup failed: no memory");
    }
    if (state.shutdown_name != shutdown || state.standby_name != standby || state.reading_name != reading) {
        state.shutdown_name = std::move(shutdown);
        state.standby_name = std::move(standby);
        state.reading_name = std::move(reading);
        RefreshWallpaperOverlays(true);
    }
}

void OnActiveHydrated(void* /*user*/) {
    const auto& state = Wallpaper_State();
    if (!state.screen_alive) {
        return;
    }
    RefreshActiveName();
    if (state.mode == UiMode::kPreview) {
        UpdateEnableButtonUi();
    }
}

void CollectWallpapers() {
    auto& list = Wallpaper_State().list;
    // 先同步壁纸库版本：保存/删除后旧页视图与快照作废，避免把过期列表当缓存继续沿用。
    CheckPageSnapshots();
    // 回到第一页且已有内容或快照时先按缓存渲染，再后台刷新目录，避免重新进入先闪加载态。
    const bool keep_page = list.list_page == 0 && list.loaded_page == 0 && !list.files.empty() && !list.failed;
    list.list_page = 0;
    if (!keep_page) {
        RestorePageSnapshotView(0);
    }
    const bool has_view = list.loaded_page == 0 && !list.files.empty() && !list.failed;
    RequestWallpaperDirectory(true, has_view);
}

void CancelWallpaperDirectory() {
    s_wallpaper_directory.Cancel();
    if (s_wallpaper_directory_timer) {
        lv_timer_del(s_wallpaper_directory_timer);
    }
    s_wallpaper_directory_timer = nullptr;
    s_requested_page = -1;
    Wallpaper_State().list.refreshing = false;
}

int Wallpaper_ListPageCount() {
    return s_wallpaper_directory.Pages();
}

void Wallpaper_ClampListPage() {
    const int pages = Wallpaper_ListPageCount();
    if (Wallpaper_State().list.list_page < 0) {
        Wallpaper_State().list.list_page = 0;
    }
    if (Wallpaper_State().list.list_page >= pages) {
        Wallpaper_State().list.list_page = pages - 1;
    }
}

// 先移除还在引用 RasterImage 的 lv_image，再释放像素缓冲。
void DetachRasterUsers() {
    if (Wallpaper_State().ui.preview_img != nullptr) {
        lv_image_set_src(Wallpaper_State().ui.preview_img, nullptr);
        lv_obj_add_flag(Wallpaper_State().ui.preview_img, LV_OBJ_FLAG_HIDDEN);
    }
    if (Wallpaper_State().ui.list_host != nullptr) {
        lv_obj_clean(Wallpaper_State().ui.list_host);
        Wallpaper_State().ui.list_empty = nullptr;
    }
}

static void CreateGridCell(lv_obj_t* parent, int index, lv_coord_t cell_w, lv_coord_t cover_h) {
    lv_obj_t* cell = lv_obj_create(parent);
    lv_obj_remove_style_all(cell);
    lv_obj_set_size(cell, cell_w, cover_h);
    lv_obj_set_style_radius(cell, Wallpaper_State().ui.manage_button ? ReadingX(10) : kCoverRadius, 0);
    lv_obj_set_style_border_width(cell, kGridFrameBorder, 0);
    lv_obj_set_style_border_color(cell, UiColorForeground(), 0);
    lv_obj_set_style_pad_all(cell, kGridFrameBorder, 0);
    lv_obj_set_style_bg_color(cell, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
    lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_DisableScroll(cell);
    HapticAttachClick(cell);
    lv_obj_add_event_cb(cell, Wallpaper_OnRowClicked, LV_EVENT_SHORT_CLICKED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    lv_obj_add_event_cb(cell, Wallpaper_OnRowLongPressed, LV_EVENT_LONG_PRESSED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(index)));

    PaintCellThumb(index);
    UpdateWallpaperCell(cell, index, true);
}

void PaintCellThumb(int index, bool details) {
    lv_obj_t* cell = FindCell(index);
    if (!cell) {
        return;
    }
    StripCellThumb(cell);
    if (index >= static_cast<int>(Wallpaper_State().list.thumbs.size())) {
        ShowCellStatus(cell, LangString_WALLPAPER_LOADING);
        return;
    }
    RasterImage* img = Wallpaper_State().list.thumbs[static_cast<size_t>(index)].get();
    if (img == nullptr) {
        const auto error = Wallpaper_State().list.files[static_cast<size_t>(index)].thumb_error;
        if (error == ImageDecodeError::kNone) {
            ShowCellStatus(cell, LangString_WALLPAPER_LOADING);
        } else {
            char message[80] = {};
            Wallpaper_FormatDecodeFailure(message, sizeof(message), error,
                                          Wallpaper_State().list.files[static_cast<size_t>(index)].thumb_storage_error);
            ShowCellStatus(cell, message);
        }
        return;
    }
    if (img->empty()) {
        char message[80] = {};
        Wallpaper_FormatDecodeFailure(message, sizeof(message),
                                      Wallpaper_State().list.files[static_cast<size_t>(index)].thumb_error,
                                      Wallpaper_State().list.files[static_cast<size_t>(index)].thumb_storage_error);
        ShowCellStatus(cell, message);
        return;
    }
    img->BindDsc();
    lv_obj_t* thumb = lv_image_create(cell);
    lv_image_set_src(thumb, &img->dsc);
    EpdSetContentRole(thumb, EpdContentRole::WallpaperThumbnail);
    lv_obj_set_size(thumb, img->width, img->height);
    lv_obj_center(thumb);
    lv_obj_move_to_index(thumb, 0);
    lv_obj_clear_flag(thumb, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_clip_corner(cell, true, 0);
    if (details) {
        UiPageLifecycle::MarkDetails(thumb);
    }
}

struct WallpaperWarmCancel {
    uint32_t epoch = 0;
};

static bool WallpaperWarmCancelled(void* context) {
    const auto* cancel = static_cast<const WallpaperWarmCancel*>(context);
    const auto& state = Wallpaper_State();
    return !state.screen_alive.load() || state.decode_paused.load() || cancel->epoch != state.epoch.load() ||
           SdAccessIsQuiescing();
}

// 回翻页预取：取 SD 目录页缓存中的前一页条目，把尚未命中的缩略图解码进内存与磁盘缓存。
static void WarmNeighborThumbsImpl(int page, uint32_t epoch, int width, int height) {
    WallpaperWarmCancel cancel{epoch};
    if (WallpaperWarmCancelled(&cancel)) {
        return;
    }
    SdDirectoryPage::Result result;
    if (!s_wallpaper_directory.RecallPage(page, result) || !result.ok) {
        return;
    }
    for (const auto& entry : result.entries) {
        if (WallpaperWarmCancelled(&cancel)) {
            return;
        }
        RasterImage image;
        if (GetListThumbnail(entry.path.c_str(), width, height, entry.bytes, entry.mtime, image)) {
            continue;
        }
        FirmwarePrefetchScope prefetch(size_t(width) * size_t(height) * 2 + 256 * 1024);
        if (!prefetch.Valid()) {
            return;
        }
        if (DecodeImageFileToL8(entry.path.c_str(), width, height, image, WallpaperWarmCancelled, &cancel) &&
            !WallpaperWarmCancelled(&cancel) && prefetch.Valid()) {
            CacheListThumbnail(entry.path.c_str(), width, height, entry.bytes, entry.mtime, image);
        }
    }
}

void Wallpaper_ScheduleNeighborWarm() {
    auto& state = Wallpaper_State();
    const int page = state.list.list_page - 1;  // 前一页；后一页由目录预取覆盖
    const int width = s_thumb_width.load(), height = s_thumb_height.load();
    if (page < 0 || width <= 0 || height <= 0 || state.mode != UiMode::kList || !state.screen_alive.load() ||
        state.decode_paused.load()) {
        return;
    }
    if (s_warm_busy.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    const uint32_t epoch = state.epoch.load();
    if (!TaskExecutor::Schedule(
            [page, epoch, width, height] {
                try {
                    WarmNeighborThumbsImpl(page, epoch, width, height);
                } catch (const std::bad_alloc&) {
                    ESP_LOGW(TAG, "neighbor thumb warm stopped: no memory");
                }
                s_warm_busy.store(false, std::memory_order_release);
            },
            TaskDomain::Image)) {
        s_warm_busy.store(false, std::memory_order_release);
    }
}

void RebuildListPage() {
    auto& state = Wallpaper_State();
    if (!state.screen_alive || state.ui.list_host == nullptr) {
        return;
    }
    CheckPageSnapshots();
    if (state.sd_ready && (s_requested_dir != SD_PATH_WALLPAPER || s_requested_page != state.list.list_page)) {
        const bool has_old_view = state.list.loaded_page >= 0 && state.list.loaded_page != state.list.list_page &&
                                  !state.list.files.empty() && !state.list.failed;
        if (has_old_view && TryAdoptPageSnapshot(state.list.list_page)) {
            // 目标页快照命中：直接换内容，不再请求目录。
            CancelThumbFill();
            if (s_wallpaper_directory_timer) {
                lv_timer_del(s_wallpaper_directory_timer);
                s_wallpaper_directory_timer = nullptr;
            }
            s_requested_page = state.list.list_page;
            state.list.loading = false;
            state.list.refreshing = false;
            state.list.failed = false;
            state.list.error = {};
        } else {
            // 翻页未命中快照：旧页保持显示，目标页目录回来后再替换，避免先闪整屏加载态。
            RequestWallpaperDirectory(false, true);
        }
    }
    if (state.list.loading && !state.list.files.empty() && esp_timer_get_time() - state.list.requested_us < 180000) {
        return;
    }
    const bool has_message = !state.sd_ready || state.list.loading || state.list.failed || state.list.files.empty();
    if (has_message) {
        lv_obj_clean(state.ui.list_host);
        state.ui.list_empty = nullptr;
        Wallpaper_DisableScroll(state.ui.list_host);
        RefreshWallpaperPageNumber();
        if (!state.sd_ready) {
            Wallpaper_ShowMessage(state.ui.list_host, StorageErrorText(state.storage_error));
            CancelThumbFill();
        } else if (state.list.loading || state.list.refreshing || state.list.failed) {
            Wallpaper_ShowMessage(state.ui.list_host,
                                  (state.list.loading || state.list.refreshing) ? LangString_BOOK_LOADING
                                                                                 : StorageErrorText(state.list.error));
        } else {
            char tip[96];
            std::snprintf(tip, sizeof(tip), LangString_WALLPAPER_EMPTY_FMT, SdUserPath(SD_PATH_WALLPAPER));
            Wallpaper_ShowMessage(state.ui.list_host, tip);
            CancelThumbFill();
        }
        return;
    }

    Wallpaper_ClampListPage();
    const lv_coord_t cell_w = state.list.grid_cell_w;
    const lv_coord_t cover_h = state.list.grid_cover_h;
    const int end = std::min(state.list.list_per_page, static_cast<int>(state.list.files.size()));
    DropMisfitThumbs(state.list.files, state.list.thumbs);
    // 网格已是同数量九宫格时只换每格内容，不销毁整页控件，翻页命中一次刷新。
    const bool reuse_cells = state.ui.list_empty == nullptr &&
                             lv_obj_get_child_count(state.ui.list_host) == static_cast<uint32_t>(end) &&
                             lv_obj_get_style_layout(state.ui.list_host, LV_PART_MAIN) == LV_LAYOUT_FLEX;
    if (!reuse_cells) {
        lv_obj_clean(state.ui.list_host);
        state.ui.list_empty = nullptr;
        Wallpaper_DisableScroll(state.ui.list_host);
        lv_obj_set_style_layout(state.ui.list_host, LV_LAYOUT_FLEX, 0);
    }
    RefreshWallpaperPageNumber();
    for (int i = 0; i < end; ++i) {
        if (reuse_cells) {
            PaintCellThumb(i);
            if (auto* cell = FindCell(i)) {
                UpdateWallpaperCell(cell, i, true);
            }
        } else {
            CreateGridCell(state.ui.list_host, i, cell_w, cover_h);
        }
    }
    bool missing = false;
    for (int i = 0; i < end; ++i) {
        if (static_cast<size_t>(i) >= state.list.thumbs.size() ||
            state.list.thumbs[static_cast<size_t>(i)] == nullptr) {
            missing = true;
            break;
        }
    }
    if (state.mode == UiMode::kList) {
        if (missing) {
            state.lifecycle.DeferDetails(ScheduleThumbFill);
        } else {
            Wallpaper_ScheduleNeighborWarm();
        }
    }
}

void RequestWallpaperListRebuild() {
    if (Wallpaper_State().wallpaper_paint.paint == nullptr) {
        Wallpaper_State().wallpaper_paint.paint = PaintWallpaperList;
    }
    ScreenPaintCoalesceRequest(&Wallpaper_State().wallpaper_paint);
}

void Wallpaper_RequestPageRefresh() {
    EpdCancelPageTurn();
    EpdRequestScreenChange();
    if (Wallpaper_State().ui.screen != nullptr) {
        if (Wallpaper_State().ui.screen == lv_screen_active()) {
            EpdRequestContentChange();
        }
        lv_obj_invalidate(Wallpaper_State().ui.screen);
    }
}

static void OnWallpaperBack(lv_event_t* event) {
    if (Wallpaper_State().list.multi) {
        OnWpMultiCancel(event);
    } else if (!Wallpaper_ReturnToReading(true)) {
        ScreenNavigateBack();
    }
}

static void OnWallpaperManage(lv_event_t* event) {
    if (Wallpaper_State().list.multi) {
        OnWpMultiCancel(event);
    } else {
        Wallpaper_OnBlankLongPressed(event);
    }
}

static void BuildWallpaperHeader(lv_obj_t* parent) {
    auto& ui = Wallpaper_State().ui;
    const auto* font = UiFont(UiFontRole::Caption);
    auto* header = ScreenCreatePageHeader(parent, 0);
    auto* back = ScreenCreateBackButton(header, OnWallpaperBack);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, kScreenListSideInset, 0);

    const int action_text = ScreenMeasureTextWidth(font, LangString_READING_MANAGE);
    const int manage_width = std::max<int>(ReadingX(85), ReadingX(24) + action_text);
    auto* manage = lv_button_create(header);
    lv_obj_remove_style_all(manage);
    lv_obj_set_size(manage, manage_width, UiSy(32));
    lv_obj_align(manage, LV_ALIGN_RIGHT_MID, -kScreenListSideInset, 0);
    Wallpaper_DisableScroll(manage);
    HapticAttachClick(manage);
    lv_obj_add_event_cb(manage, OnWallpaperManage, LV_EVENT_CLICKED, nullptr);
    lv_obj_set_style_radius(manage, LV_RADIUS_CIRCLE, 0);
    ReadingSetSurface(manage);
    lv_obj_set_style_bg_image_src(manage, nullptr, LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(manage, UiColorForeground(), LV_STATE_CHECKED);
    lv_obj_set_style_text_color(manage, UiColorBackground(), LV_STATE_CHECKED);
    EpdSetContentRole(manage, EpdContentRole::UiAntialias);
    ui.manage_button = manage;
    auto* manage_label = lv_label_create(manage);
    Wallpaper_DisableScroll(manage_label);
    lv_label_set_text(manage_label, LangString_READING_MANAGE);
    lv_obj_set_style_text_font(manage_label, font, 0);
    lv_obj_center(manage_label);

    ui.status_label = ScreenCreatePageTitle(header, LangString_HOME_APP_WALLPAPER,
                                             kScreenListSideInset + manage_width + UiSx(4));
}

static bool OnWallpaperPageGesture(void*, int direction) {
    const auto& state = Wallpaper_State();
    if (state.mode != UiMode::kList || state.list.loading || state.list.failed ||
        Wallpaper_OperationPending(WallpaperOperation::Delete)) {
        return false;
    }
    // 即使已在首/末页也消费本次滑动，避免松手后落到缩略图上触发点击进详情。
    WallpaperPageRepeatStep(direction);
    return true;
}

static void OnWallpaperListGesture(lv_event_t* event) {
    ScreenHandlePagedGesture(event, OnWallpaperPageGesture, nullptr);
}

static void BuildWallpaperFooter(lv_obj_t* scr, bool reading) {
    auto& ui = Wallpaper_State().ui;
    auto* foot = lv_obj_create(scr);
    lv_obj_remove_style_all(foot);
    lv_obj_set_size(foot, LV_HOR_RES, kFooterH);
    lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, 0);
    Wallpaper_DisableScroll(foot);
    lv_obj_clear_flag(foot, LV_OBJ_FLAG_CLICKABLE);
    ui.footer = foot;
    if (reading) {
        EpdSetContentRole(foot, EpdContentRole::UiMonochrome);
    }

    const auto* font = reading ? UiFont(UiFontRole::Caption) : Wallpaper_UiFont();
    ui.multi_bar = ScreenCreateMultiSelectBar(foot, font, OnWpMultiCancel, OnWpMultiSelectAll, OnWpMultiRemove);
}

void BuildListBody(lv_obj_t* scr, lv_coord_t status_h) {
    auto& list = Wallpaper_State().list;
    const bool reading = UiThemeIsReading();
    list.body_h = LV_VER_RES - status_h - (reading ? 0 : kFooterH);
    const int body_h = list.body_h - (reading ? kFooterH : 0);
    const int top = reading ? kScreenListContentTop : kPad;
    const int width = reading ? kScreenListContentWidth : Wallpaper_ContentWidth();
    const int height = body_h - top - (reading ? 0 : kPad);
    const int min_gap = reading ? ReadingX(39) : kGridColGap;
    list.grid_cell_w = (width - min_gap * (kGridCols - 1)) / kGridCols;
    const int gap = reading ? (width - kGridCols * list.grid_cell_w) / (kGridCols - 1) : kGridColGap;
    list.grid_cover_h = std::max<int>(72, (height - kGridRowGap * (kGridRows - 1)) / kGridRows);

    lv_obj_t* list_body = lv_obj_create(scr);
    lv_obj_remove_style_all(list_body);
    lv_obj_set_size(list_body, LV_HOR_RES, body_h);
    lv_obj_align(list_body, LV_ALIGN_TOP_MID, 0, status_h);
    Wallpaper_DisableScroll(list_body);
    lv_obj_add_flag(list_body, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(list_body, Wallpaper_OnBlankLongPressed, LV_EVENT_LONG_PRESSED, nullptr);
    ScreenConfigurePagedViewport(list_body, true);
    lv_obj_add_event_cb(list_body, DrawWallpaperPageBar, LV_EVENT_DRAW_POST_END, nullptr);
    lv_obj_add_event_cb(list_body, OnWallpaperListGesture, LV_EVENT_GESTURE, nullptr);
    Wallpaper_State().ui.list_body = list_body;
    if (reading) {
        BuildWallpaperHeader(list_body);
    }

    lv_obj_t* list_host = lv_obj_create(list_body);
    lv_obj_remove_style_all(list_host);
    lv_obj_set_size(list_host, width, height);
    lv_obj_align(list_host, LV_ALIGN_TOP_MID, 0, top);
    lv_obj_set_flex_flow(list_host, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(list_host, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(list_host, kGridRowGap, 0);
    lv_obj_set_style_pad_column(list_host, gap, 0);
    Wallpaper_DisableScroll(list_host);
    lv_obj_clear_flag(list_host, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_State().ui.list_host = list_host;
    BuildWallpaperFooter(scr, reading);
}

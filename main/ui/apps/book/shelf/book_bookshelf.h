#pragma once

#include <cstdint>
#include <string>
#include <lvgl.h>
#include "business/reader/reader.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/widgets/screen_layout.h"

// 源值对齐 397 book_screen；经 UiSx/UiSy 同比例到 470
constexpr lv_coord_t kShelfCheckSize = UiSx(24);       // 封面角勾选
constexpr lv_coord_t kShelfCoverCheckSize = UiSx(40);  // 封面右上跨边圆圈
constexpr uint64_t kShelfCheckPaintDebounceUs = 280000;
constexpr int kShelfCols = 3;
constexpr int kShelfRows = 3;  // 每页固定 3×3
constexpr lv_coord_t kShelfColGap = UiSx(12);
constexpr lv_coord_t kShelfRowGap = UiSy(16);    // 上下两排间距
constexpr lv_coord_t kShelfListRowH = UiSy(52);  // 列表行高（含底部分隔线）
constexpr lv_coord_t kShelfListColGap = UiSx(10);
constexpr lv_coord_t kShelfListTailGap = UiSx(8);   // 文件名与右侧大小/> 间距
constexpr lv_coord_t kShelfViewToggleH = UiSy(34);  // 切换外框高度
constexpr lv_coord_t kShelfViewBtnW = UiSx(80);     // 单侧按钮宽，容纳中英文文案
constexpr lv_coord_t kShelfViewBtnH = UiSy(32);     // 单侧按钮高度

// 普通主题书架「留白·静读」精确像素坐标（与静态原型 bookshelf_quiet 一致，680×1212 内容区）
constexpr lv_coord_t kQuietShelfMx = 32;            // 内容左右边距，内容宽 616
constexpr lv_coord_t kQuietShelfW = 616;
constexpr lv_coord_t kQuietShelfCoverW = 172;
constexpr lv_coord_t kQuietShelfCoverH = 240;
constexpr lv_coord_t kQuietShelfCoverPad = 4;
constexpr lv_coord_t kQuietShelfCoverBorder = 2;
constexpr lv_coord_t kQuietShelfCellW = 192;        // 三列单元格宽，列间距 20（步长 212）
constexpr lv_coord_t kQuietShelfPitchX = 212;
constexpr lv_coord_t kQuietShelfPitchY = 294;       // 行距：第 3 排底 880 正好贴视口底，下一排起点 882 被视口裁掉
constexpr lv_coord_t kQuietShelfTabsTop = 120;      // 第二行：本机/微信读书 文字 Tab
constexpr lv_coord_t kQuietShelfSearchTop = 184;    // 搜索栏（下移给 Tab 让位）
constexpr lv_coord_t kQuietShelfMetaTop = 244;      // 元信息行
constexpr lv_coord_t kQuietShelfGridTop = 286;      // 滚动书库区起点（286..1108）
constexpr lv_coord_t kQuietShelfCellH = 292;        // 240 封面 + 6 间距 + 标题行（与 PitchY 一致，避免末行书名被裁）
constexpr lv_coord_t kQuietShelfCheckSize = 30;     // 内嵌封面右上角勾选圆
constexpr lv_coord_t kQuietShelfListPitch = 110;    // 列表行高（无分隔线）
constexpr lv_coord_t kQuietShelfPageH = 880;        // 每页滚动高度：3 行网格 / 8 行列表（286..1166）
constexpr lv_coord_t kQuietShelfContentH = kQuietShelfPageH; // 可滚动视口高度
constexpr lv_coord_t kQuietShelfFooterTop = 1128;   // 底部多选动作栏 / 进度条槽起点
constexpr lv_coord_t kQuietShelfProgressTop = 1172; // 底部滚动进度条屏幕 y（贴近内容底 1162，减少进度条上方留白）

/** @brief 退出阅读主题的书架搜索、返回父目录或离开根目录。 */
void NavigateBackFromShelf();

/** @brief 创建书架网格页 */
lv_obj_t* CreateBookshelfScreen();

/** @brief 渲染书架当前页 */
bool RenderBookshelfPage();

/** @brief 按当前书架布局计算列表和封面区域的内容宽度。 */
lv_coord_t ShelfContentWidth();

/** @brief 刷新普通主题书架元信息行（共 N 项 / 已选 N 项 与管理/提示文字）。 */
void UpdateShelfQuietMeta();

/** @brief 异步打开书架 */
void OpenBookshelfAsync(void* user_data);

// 列表/删除/多选：见 book_shelf_ops.h

#pragma once

#include <lvgl.h>

// 静读主题书架：本机/微信读书 Tab、视图排序菜单、滚动进度与微信读书书架/登录/下载界面。

/** @brief 创建页头右侧图标、第二行 Tab、同步按钮与底部滚动进度条（静读主题创建书架时调用） */
void WereadUiSetupQuietChrome(lv_obj_t* body, lv_obj_t* foot, lv_coord_t status_height);

/** @brief 切换书架来源 Tab：0 本机 1 微信读书 2 公众号 */
void WereadUiSwitchTab(int tab);

/** @brief 刷新 Tab/按钮/元信息显示（不重建内容） */
void WereadUiRefreshChrome();

/** @brief 屏幕销毁时清理定时器与静态引用 */
void WereadUiOnScreenDeleted();

/** @brief 进入书架时触发自动同步判断 */
void WereadUiAutoSync();

/** @brief 微信读书 Tab 渲染入口（由 RenderBookshelfPage 调用） */
void WereadRenderShelfPage();

/** @brief 更新底部滚动进度条 */
void WereadUiUpdateProgress();

/** @brief 当前排序方式（0 最近阅读 1 最近加入 2 书名 3 作者） */
int WereadUiSortMode();

/** @brief 整页翻动：direction >0 下一页，<0 上一页；返回 true 表示已处理（滚到底也吞掉） */
bool WereadShelfTurnPage(int direction);

/** @brief 当前滚动页索引（0 起） / 总页数 */
int WereadShelfPageIndex();
int WereadShelfPageCount();

/** @brief 空态/无内容时隐藏底部进度条并清空页数 */
void WereadUiHideProgress();
void WereadUiResetScrollPages();

/** @brief 静读主题分页容器：清理 list_body 并按页数创建内容层（每页一整屏、末页补白），滚回顶部。
 *  stride_override > 0 时按自定义页步长（如公众号账号列表），否则按当前视图模式。 */
lv_obj_t* WereadUiPrepareScrollContent(int pages, lv_coord_t stride_override = 0, lv_coord_t page_h = 0);

/** @brief 是否处于「本机/微信读书」Tab 模式（静读主题） */
void WereadUiApplySortToLocal();  // 本地列表排序辅助（由目录页回调调用）

/** @brief 当前是否有微信读书弹层（详情 Sheet / 登录页 / 排序菜单）打开 */
bool WereadUiOverlayActive();

/** @brief 关闭最上层的微信读书弹层；返回 true 表示已消费返回键/手势 */
bool WereadUiCloseOverlay();

/** @brief 书城翻页键：上一页（返回 true 表示已消费）/ 下一页（含触底自动加载更多） */
bool WereadUiStorePrevPage();
void WereadUiStoreNextPage();

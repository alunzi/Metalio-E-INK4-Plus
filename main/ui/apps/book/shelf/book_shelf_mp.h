#pragma once

#include <lvgl.h>

// 公众号（书架第三 Tab）：
// - 账号列表渲染进书架 list_body（复用书架的滚动/进度条/手势）；
// - 往期文章列表与正文为挂在书架 screen 上的全屏层（overlay），
//   通过 WereadUiOverlayActive / WereadUiStorePrevPage / NextPage / CloseOverlay 路由按键。

/** @brief 渲染「公众号」Tab 账号列表（进入 Tab 或页面重建时调用；会触发一次账号刷新）。 */
void MpUiRenderAccounts();

/** @brief 书架 400ms 定时器驱动：请求完成检测、图片轮询与懒加载、局部重绘。 */
void MpUiTick();

/** @brief 离开「公众号」Tab：关闭文章列表/正文层。 */
void MpUiLeaveTab();

/** @brief 书架 screen 销毁时清理。 */
void MpUiOnScreenDeleted();

/** @brief 是否有公众号弹层（文章列表或正文）。 */
bool MpUiOverlayActive();

/** @brief 返回/上翻：滚动上翻，到顶时正文→列表→账号页；返回 true 表示已消费。 */
bool MpUiPrevPage();

/** @brief 下翻一屏。 */
void MpUiNextPage();

/** @brief 直接关闭全部弹层回到账号列表；返回 true 表示已消费。 */
bool MpUiCloseOverlay();

/** @brief meta 行「同步」：刷新账号列表（GET /api/mp/accounts）。 */
void MpUiSyncClicked();

/** @brief 账号数量（meta 行「已关注 N 个公众号」）。 */
int MpUiAccountCount();

/** @brief 是否正在刷新账号列表。 */
bool MpUiSyncing();

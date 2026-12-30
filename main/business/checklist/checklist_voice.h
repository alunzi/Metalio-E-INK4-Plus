#pragma once

#include <stdbool.h>
#include "business/checklist/checklist_service.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool ok;                                   // 识别并新增成功
    char text[256];                            // 识别出的原始文本
    char error[80];                            // 失败原因（可直接展示）
    char item_id[CHECKLIST_CACHE_ID_LEN];      // 新增条目 id（用于撤销）
    char title[CHECKLIST_CACHE_TITLE_LEN];     // 新增条目标题
    char plan_date[CHECKLIST_CACHE_DATE_LEN];  // 计划日期
    char plan_time[CHECKLIST_CACHE_TIME_LEN];  // 计划时间
} checklist_voice_outcome_t;

typedef enum {
    CHECKLIST_VOICE_IDLE = 0,
    CHECKLIST_VOICE_CAPTURING = 1,   // 正在采音
    CHECKLIST_VOICE_RECOGNIZING = 2, // 正在上传识别
} checklist_voice_state_t;

#ifdef __cplusplus
}

/**
 * @brief 开始采音（按住说话）。同一时刻只允许一路，已在进行时返回 false。
 */
bool ChecklistVoiceStart();

/** @brief 松手：结束采音并上传识别（结果通过 ChecklistVoicePoll 取得）。 */
void ChecklistVoiceStop();

/** @brief 取消本次语音：停止采音，结果丢弃（离页/待机时调用）。 */
void ChecklistVoiceCancel();

/** @brief 当前语音模块状态。 */
checklist_voice_state_t ChecklistVoiceGetState();

/** @brief 取走已完成的结果（非阻塞），返回 true 表示 out 已填充；无结果返回 false。 */
bool ChecklistVoicePoll(checklist_voice_outcome_t* out);

#endif

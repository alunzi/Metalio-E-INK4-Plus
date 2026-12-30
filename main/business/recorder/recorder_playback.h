#pragma once

#include <cstdint>
#include <string>

struct RecorderPlaybackInfo {
    bool active = false;       // 播放会话进行中（含正在获取音频硬件）
    std::string name;          // 当前播放的录音文件名
    uint32_t position_ms = 0;  // 已播放时长
    uint32_t duration_ms = 0;  // 录音总时长
    std::string error;         // 最近一次播放失败原因（非空表示上次播放失败）
};

/** @brief 开始播放本地录音（16kHz 单声道 16bit WAV）；若正在播放会先停止 */
bool RecorderPlaybackStart(const std::string& name, std::string* error = nullptr);

/** @brief 请求停止当前播放（异步，后台任务自行收尾） */
void RecorderPlaybackStop();

/** @brief 请求停止并等待后台任务退出，最多等待 timeout_ms（删除/录音/离页前调用） */
void RecorderPlaybackStopAndWait(uint32_t timeout_ms = 800);

/** @brief 查询当前播放状态与进度 */
void RecorderPlaybackGetInfo(RecorderPlaybackInfo& out);

/** @brief 取走并清除最近一次播放失败原因，没有则返回 false */
bool RecorderPlaybackTakeError(std::string& out);

/** @brief 播放状态/进度变化计数，用于界面节流刷新 */
uint32_t RecorderPlaybackRevision();

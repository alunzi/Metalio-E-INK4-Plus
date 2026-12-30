#pragma once

#include <stdint.h>
#include <string>
#include <vector>

enum class RecorderPhase : int {
    Idle = 0,
    Recording = 1,
    Paused = 2,
    Saving = 3,
};

enum class RecordingCloud : int {
    Local = 0,       // 仅本地，待上传
    Uploading = 1,   // 上传中（progress 0-100）
    Transcribing = 2, // 已提交，NAS 转写/生成纪要中
    Done = 3,        // 已转写并生成纪要
    Failed = 4,      // 失败可重试
};

struct RecordingItem {
    std::string name;       // 文件名，如 20261230_1012.wav
    std::string created;    // "YYYY-MM-DD HH:MM"
    uint64_t size = 0;
    uint32_t duration_ms = 0;
    RecordingCloud cloud = RecordingCloud::Local;
    int progress = 0;       // 上传百分比
    std::string error;      // 失败原因
    std::string task_id;    // 服务端转写任务 id
    std::string minutes_title;
    std::string summary;
    std::string minutes_text;  // 完整纪要文本（用于设备内阅读）
    int todos = 0;
    int decisions = 0;
};

// ---- 录音控制（UI 线程调用） ----
bool RecorderStart();
void RecorderPause(bool paused);
void RecorderStop(bool discard);
RecorderPhase RecorderGetPhase();
uint32_t RecorderGetDurationMs();
const char* RecorderGetError();
bool RecorderTakeFinishedName(std::string& out);
bool RecorderRecordingBusy();

// ---- 边录边传 / 实时转写状态 ----
struct RecorderLiveInfo {
    bool active = false;         // 实时上传会话已建立
    bool failed = false;         // 实时链路不可用（离线/出错），停止后走整文件上传
    uint32_t transcript_chars = 0;  // 云端实时转写累计字数
    uint32_t processed_ms = 0;      // 云端已转写时长
    uint32_t uploaded_bytes = 0;    // 已流式上传的 PCM 字节
    std::string tail;               // 最新转写片段（用于界面展示）
};

uint32_t RecorderLiveRevision();
void RecorderGetLiveInfo(RecorderLiveInfo& out);

// ---- 列表与云端状态 ----
void RecorderRefreshList();
void RecorderGetItems(std::vector<RecordingItem>& out);
uint32_t RecorderListRevision();
bool RecorderFindItem(const std::string& name, RecordingItem& out);
uint64_t RecorderFreeBytes();
bool RecorderDelete(const std::string& name);
bool RecorderStartUpload(const std::string& name);
void RecorderPollCloud();
bool RecorderUploadBusy();

#pragma once

#include <string>

// 语音搜书：复用设备录音链路录制 16k 单声道 WAV，上传 NAS 转写后返回搜索关键词。
enum class WereadVoiceState : int {
    kIdle = 0,
    kCapturing = 1,
    kRecognizing = 2,
};

struct WereadVoiceOutcome {
    bool ok = false;
    std::string keyword;
    std::string error;
};

bool WereadVoiceStart();
void WereadVoiceStop();
void WereadVoiceCancel();
WereadVoiceState WereadVoiceGetState();
bool WereadVoicePoll(WereadVoiceOutcome* out);

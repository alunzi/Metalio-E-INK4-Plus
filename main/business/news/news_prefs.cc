#include <algorithm>
#include "news_prefs.h"
#include "infra/storage/settings.h"

const int kNewsFontSizes[kNewsFontLevelCount] = {25, 30, 35, 40};
const int kNewsLineSpaces[kNewsLineLevelCount] = {4, 8, 14};

static constexpr const char* kSettingsNs = "news";
static constexpr const char* kKeyFontLevel = "font_level";
static constexpr const char* kKeyLineLevel = "line_level";

static NewsDisplayPrefs s_prefs;
static bool s_loaded = false;

static int ClampLevel(int value, int count) {
    return std::clamp(value, 0, count - 1);
}

static void SavePrefs(const NewsDisplayPrefs& prefs) {
    Settings settings(kSettingsNs, true);
    if (!settings.SetInt(kKeyFontLevel, prefs.font_level) || !settings.SetInt(kKeyLineLevel, prefs.line_level)) {
        return;
    }
    settings.Commit();
}

const NewsDisplayPrefs& NewsPrefsGet() {
    if (!s_loaded) {
        Settings settings(kSettingsNs, false);
        NewsDisplayPrefs loaded;
        loaded.font_level = static_cast<uint8_t>(
            ClampLevel(settings.GetInt(kKeyFontLevel, loaded.font_level), kNewsFontLevelCount));
        loaded.line_level = static_cast<uint8_t>(
            ClampLevel(settings.GetInt(kKeyLineLevel, loaded.line_level), kNewsLineLevelCount));
        s_prefs = loaded;
        s_loaded = true;
    }
    return s_prefs;
}

void NewsPrefsSetFontLevel(int level) {
    const int next = ClampLevel(level, kNewsFontLevelCount);
    auto& prefs = const_cast<NewsDisplayPrefs&>(NewsPrefsGet());
    if (prefs.font_level == next) {
        return;
    }
    prefs.font_level = static_cast<uint8_t>(next);
    SavePrefs(prefs);
}

void NewsPrefsSetLineLevel(int level) {
    const int next = ClampLevel(level, kNewsLineLevelCount);
    auto& prefs = const_cast<NewsDisplayPrefs&>(NewsPrefsGet());
    if (prefs.line_level == next) {
        return;
    }
    prefs.line_level = static_cast<uint8_t>(next);
    SavePrefs(prefs);
}

int NewsPrefsFontPx() {
    const auto& prefs = NewsPrefsGet();
    return kNewsFontSizes[std::clamp<int>(prefs.font_level, 0, kNewsFontLevelCount - 1)];
}

int NewsPrefsLineSpace() {
    const auto& prefs = NewsPrefsGet();
    return kNewsLineSpaces[std::clamp<int>(prefs.line_level, 0, kNewsLineLevelCount - 1)];
}

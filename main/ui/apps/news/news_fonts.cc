#include <algorithm>
#include <cstdio>
#include <sys/stat.h>
#include "news_fonts.h"
#include "boards/common/storage/sd_access.h"
#include "infra/storage/sd_paths.h"
#include "ui/common/drawing/font/ttf_runtime.h"
#include "ui/common/drawing/font/ui_fonts.h"

static TtfRuntime* s_body = nullptr;
static TtfRuntime* s_title = nullptr;
static TtfRuntime* s_retired[8] = {};
static int s_retired_count = 0;
static NewsFontSet s_set;

static void RetireCurrent() {
    for (TtfRuntime* font : {s_body, s_title}) {
        if (font == nullptr) {
            continue;
        }
        if (s_retired_count >= static_cast<int>(sizeof(s_retired) / sizeof(s_retired[0]))) {
            TtfRuntimeClose(s_retired[0]);
            std::move(s_retired + 1, s_retired + s_retired_count, s_retired);
            --s_retired_count;
        }
        s_retired[s_retired_count++] = font;
    }
    s_body = nullptr;
    s_title = nullptr;
}

static void SetBuiltinFonts(int body_px, int line_space) {
    const auto* title = UiFont(UiFontRole::TitleEmphasis);
    if (title == nullptr) {
        title = UiFont(UiFontRole::Large);
    }
    const auto* body = body_px <= 25 ? UiFont(UiFontRole::Caption) : UiFont(UiFontRole::Body);
    s_set.title = title;
    s_set.body = body;
    s_set.body_px = body_px;
    s_set.line_space = line_space;
    s_set.vector = false;
}

static bool FileExists(const char* path) {
    SdAccessTransaction access;
    if (!access) {
        return false;
    }
    struct stat st = {};
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

static bool FindVectorFont(char* out, size_t size) {
    const char* system = UiFontFile();
    if (system != nullptr && system[0] != '\0') {
        std::snprintf(out, size, "%s/%s", SD_PATH_FONT_SRC, system);
        if (FileExists(out)) {
            return true;
        }
    }
    // 未选择系统字体时，按常见 MiSans 文件名在 fonts_ttf 中查找可用 TTF。
    static const char* const kCandidates[] = {
        "MiSans-Normal.ttf",
        "MiSans-Regular.ttf",
        "MiSans-Medium.ttf",
        "MiSans-Semibold.ttf",
    };
    for (const char* name : kCandidates) {
        std::snprintf(out, size, "%s/%s", SD_PATH_FONT_SRC, name);
        if (FileExists(out)) {
            return true;
        }
    }
    return false;
}

const NewsFontSet& NewsFontsGet() {
    if (s_set.body == nullptr) {
        SetBuiltinFonts(30, 8);
    }
    return s_set;
}

void NewsFontsApply(int body_px, int line_space) {
    body_px = std::clamp(body_px, 20, 60);
    if (s_set.vector && s_body != nullptr && s_title != nullptr && s_set.body_px == body_px) {
        s_set.line_space = line_space;
        return;
    }
    if (body_px > 30) {
        char path[SD_FILE_PATH_CAPACITY] = {};
        if (FindVectorFont(path, sizeof(path))) {
            TtfRuntime* body = TtfRuntimeOpen(path, body_px, TtfRuntimeUse::Reader);
            TtfRuntime* title =
                body != nullptr ? TtfRuntimeOpen(path, std::min(80, body_px + 4), TtfRuntimeUse::Reader) : nullptr;
            if (body != nullptr && title != nullptr) {
                RetireCurrent();
                s_body = body;
                s_title = title;
                s_set.title = TtfRuntimeFont(title);
                s_set.body = TtfRuntimeFont(body);
                s_set.body_px = body_px;
                s_set.line_space = line_space;
                s_set.vector = true;
                return;
            }
            if (title != nullptr) {
                TtfRuntimeClose(title);
            }
            if (body != nullptr) {
                TtfRuntimeClose(body);
            }
        }
    }
    RetireCurrent();
    SetBuiltinFonts(body_px, line_space);
}

void NewsFontsCommit() {
    for (int i = 0; i < s_retired_count; ++i) {
        TtfRuntimeClose(s_retired[i]);
        s_retired[i] = nullptr;
    }
    s_retired_count = 0;
}

void NewsFontsRelease() {
    RetireCurrent();
    NewsFontsCommit();
    SetBuiltinFonts(30, 8);
}

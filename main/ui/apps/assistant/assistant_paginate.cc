// assistant_paginate.cc — split from assistant_screen.cc
#include <algorithm>
#include <string_view>
#include <esp_log.h>
#include "ui/apps/assistant/assistant_paginate.h"
#include "ui/apps/assistant/assistant_screen_priv.h"
#include "business/reader/text_encoding.h"
#include "ui/common/drawing/a2ui/a2ui_math.h"

static lv_coord_t ViewportWidth() {
    const auto width = Assistant_State().layout.viewport_w;
    return width > 0 ? width : LV_HOR_RES - 2 * ScreenPageInset(kContentPadX);
}

// 气泡最大外宽与内部文本宽（与渲染层 a2ui_render 的气泡内边距保持一致）
static lv_coord_t BubbleOuterMaxWidth(BubbleRole role, lv_coord_t vw) {
    if (role == BubbleRole::kUser) {
        return std::min<lv_coord_t>(kBubbleUserMaxW, vw);
    }
    const lv_coord_t avail = vw - kBubbleAvatarSize - kBubbleAvatarGap;
    const lv_coord_t limit = avail > 160 ? avail : 160;
    return std::min<lv_coord_t>(kBubbleAiMaxW, limit);
}

static lv_coord_t BubbleInsetV(BubbleRole role) {
    return role == BubbleRole::kUser ? kBubbleUserPadV : kBubbleAiPadV + kBubbleBorder;
}

static lv_coord_t BubbleInnerWidth(BubbleRole role, lv_coord_t vw) {
    const lv_coord_t outer = BubbleOuterMaxWidth(role, vw);
    const lv_coord_t inset = role == BubbleRole::kUser ? kBubbleUserPadH : (kBubbleAiPadH + kBubbleBorder);
    const lv_coord_t inner = outer - 2 * inset;
    return inner > 64 ? inner : 64;
}

static lv_coord_t ResultCardHeight(lv_coord_t line_h) {
    const lv_coord_t caption_h = Assistant_FontLineHeight(UiFont(UiFontRole::Caption));
    const lv_coord_t bold_h = Assistant_FontLineHeight(Assistant_UiFontBold());
    const lv_coord_t title_h = line_h > bold_h ? line_h : bold_h;
    const lv_coord_t text_h = title_h + 5 + caption_h;
    const lv_coord_t content_h = text_h > kResultCardIcon ? text_h : kResultCardIcon;
    return content_h + 2 * (kResultCardPadV + kBubbleBorder);
}

struct PaginateCtx {
    int card_depth = 0;
    BubbleRole bubble_role = BubbleRole::kNone;
    bool in_bubble = false;
};

static bool HasVisibleText(std::string_view text) {
    for (size_t i = 0; i < text.size();) {
        uint32_t cp = 0;
        const size_t n = Utf8Next(reinterpret_cast<const uint8_t*>(text.data()) + i, text.size() - i, &cp);
        if (!n) {
            break;
        }
        if (cp > 0x20 && cp != 0xA0 && cp != 0x3000) {
            return true;
        }
        i += n;
    }
    return false;
}

static bool HasPageContent(const FlowList& page) {
    for (const auto& item : page) {
        switch (item.kind) {
            case FlowKind::MsgGap:
            case FlowKind::Spacer:
            case FlowKind::Divider:
            case FlowKind::CardBegin:
            case FlowKind::CardEnd:
            case FlowKind::BubbleBegin:
            case FlowKind::BubbleEnd:
                break;
            case FlowKind::Text:
            case FlowKind::Math:
            case FlowKind::Header:
            case FlowKind::ListItem:
            case FlowKind::Badge:
            case FlowKind::Status:
                if (HasVisibleText(item.text) || HasVisibleText(item.text2)) {
                    return true;
                }
                break;
            case FlowKind::RichText:
                for (const auto& span : item.spans) {
                    if (HasVisibleText(span.text)) {
                        return true;
                    }
                }
                break;
            default:
                return true;
        }
    }
    return false;
}

struct AssistantPaginateYunxinPaginationCache {
    bool valid = false;
    size_t flow_index = 0;
    const lv_font_t* font = nullptr;
    lv_coord_t width = 0, height = 0, letter_space = 0, line_height = 0;
    ChatString text;
    ChatVector<std::pair<size_t, size_t>> ranges;
    size_t page = 0, page_first_line = 0, page_flow_begin = 0;
    lv_coord_t page_text_y = 0;
    FlowList page_prefix;
} yunxin_cache;

static ChatVector<std::pair<size_t, size_t>> LineRanges(const ChatString& full, const ChatVector<ChatString>& lines,
                                                        size_t offset = 0) {
    ChatVector<std::pair<size_t, size_t>> ranges;
    ranges.reserve(lines.size());
    size_t scan = offset;
    for (const auto& line : lines) {
        const size_t begin = scan;
        scan += line.size();
        ranges.push_back({begin, scan});
        if (scan < full.size() && full[scan] == '\n') {
            ++scan;
        }
    }
    return ranges;
}

// 按视口宽把 UTF-8 文本折成物理行（含 letter_space）。
void WrapTextToLines(std::string_view text, const lv_font_t* font, lv_coord_t letter_space, lv_coord_t viewport_w,
                     ChatVector<ChatString>& lines) {
    lines.clear();
    ChatString line;
    lv_coord_t line_w = 0;
    const uint8_t* data = reinterpret_cast<const uint8_t*>(text.data());
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '\n') {
            lines.push_back(std::move(line));
            line.clear();
            line_w = 0;
            ++i;
            continue;
        }
        uint32_t cp = 0;
        const size_t n = Utf8Next(data + i, text.size() - i, &cp);
        if (n == 0) {
            break;
        }
        const lv_coord_t cw = Assistant_GlyphWidth(font, cp) + (line.empty() ? 0 : letter_space);
        if (!line.empty() && line_w + cw > viewport_w) {
            lines.push_back(std::move(line));
            line.clear();
            line_w = 0;
        }
        if (line.empty()) {
            line_w = Assistant_GlyphWidth(font, cp);
        } else {
            line_w += cw;
        }
        line.append(text.data() + i, n);
        i += n;
    }
    if (!line.empty() || lines.empty()) {
        lines.push_back(std::move(line));
    }
    // 保留正文内部空行，但末尾空白不应独占续页。
    while (!lines.empty() && !HasVisibleText(lines.back())) {
        lines.pop_back();
    }
}

ChatString JoinLines(const ChatVector<ChatString>& lines, size_t begin, size_t end) {
    ChatString out;
    for (size_t i = begin; i < end && i < lines.size(); ++i) {
        if (i > begin) {
            out.push_back('\n');
        }
        out += lines[i];
    }
    return out;
}

// 按字节范围切片 RichText spans（UTF-8 字节偏移）。
SpirVec<SpanRun> SliceSpans(const SpirVec<SpanRun>& spans, size_t byte_begin, size_t byte_end) {
    SpirVec<SpanRun> out;
    size_t off = 0;
    for (const auto& sp : spans) {
        const size_t sp_begin = off;
        const size_t sp_end = off + sp.text.size();
        off = sp_end;
        if (sp_end <= byte_begin || sp_begin >= byte_end) {
            continue;
        }
        const size_t a = byte_begin > sp_begin ? byte_begin - sp_begin : 0;
        const size_t b = byte_end < sp_end ? byte_end - sp_begin : sp.text.size();
        if (a >= b) {
            continue;
        }
        SpanRun cut;
        cut.bold = sp.bold;
        cut.text = sp.text.substr(a, b - a);
        out.push_back(std::move(cut));
    }
    return out;
}

ChatString SpansConcat(const SpirVec<SpanRun>& spans) {
    ChatString s;
    for (const auto& sp : spans) {
        s.append(sp.text.data(), sp.text.size());
    }
    return s;
}

lv_coord_t EstimateItemHeight(const FlowItem& item, lv_coord_t viewport_w, lv_coord_t viewport_h) {
    const lv_coord_t line_h = Assistant_FontLineHeight(Assistant_UiFont());
    switch (item.kind) {
        case FlowKind::MsgGap:
            return kBlockGap;
        case FlowKind::Divider:
            return kDividerH;
        case FlowKind::Spacer:
            return item.spacer_h > 0 ? item.spacer_h : kDefaultSpacerH;
        case FlowKind::CardBegin:
            return kCardPad;  // pad_top 近似；真正高度在子项累计
        case FlowKind::CardEnd:
            return kCardPad;
        case FlowKind::BubbleBegin:
        case FlowKind::BubbleEnd:
            return BubbleInsetV(item.bubble_role);
        case FlowKind::ResultCard:
            return ResultCardHeight(line_h);
        case FlowKind::Image: {
            lv_coord_t h = item.img_h > 0 ? item.img_h : kDefaultImgH;
            if (h > viewport_h) {
                h = viewport_h;
            }
            if (h < kDefaultImgMinH) {
                h = kDefaultImgMinH;
            }
            return h;
        }
        case FlowKind::Button:
            return kButtonH;
        case FlowKind::Badge:
            return line_h + kBadgeExtra;
        case FlowKind::Progress:
            return line_h + kProgressExtra + 18;
        case FlowKind::Status:
            return line_h;
        case FlowKind::Header: {
            lv_coord_t h = line_h + kHeaderExtra;
            if (!item.text2.empty()) {
                h += line_h + kHeaderSubGap;
            }
            return h;
        }
        case FlowKind::ListItem: {
            lv_coord_t h = line_h + kListItemExtra;
            if (!item.text2.empty()) {
                h += line_h + kHeaderSubGap;
            }
            return h;
        }
        case FlowKind::Text: {
            ChatVector<ChatString> lines;
            WrapTextToLines(item.text, Assistant_FontFor(item.bold), Assistant_VariantLetterSpace(item.variant.c_str()),
                            viewport_w, lines);
            return static_cast<lv_coord_t>(lines.size()) * line_h;
        }
        case FlowKind::RichText: {
            ChatVector<ChatString> lines;
            // 折行宽度按 regular 估算（bold 略宽，偏保守多留一行）
            WrapTextToLines(SpansConcat(item.spans), Assistant_UiFont(),
                            Assistant_VariantLetterSpace(item.variant.c_str()), viewport_w, lines);
            return static_cast<lv_coord_t>(lines.size()) * line_h;
        }
        case FlowKind::Math: {
            int32_t h = a2ui_math_measure_height(item.text.c_str(), item.math_display, viewport_w);
            if (h < line_h) {
                h = line_h * 2;
            }
            if (h > viewport_h) {
                h = viewport_h;
            }
            return static_cast<lv_coord_t>(h);
        }
    }
    return line_h;
}

bool IsTextLike(FlowKind k) {
    return k == FlowKind::Text || k == FlowKind::RichText;
}

void ReopenCards(FlowList& cur, const PaginateCtx& ctx, lv_coord_t& y) {
    for (int i = 0; i < ctx.card_depth; ++i) {
        FlowItem begin;
        begin.kind = FlowKind::CardBegin;
        cur.push_back(std::move(begin));
        y += kCardPad;
    }
}

void NotePageContent(size_t fi) {
    if (Assistant_State().layout.open_page_flow_begin == static_cast<size_t>(-1)) {
        Assistant_State().layout.open_page_flow_begin = fi;
    }
}

void CommitPage(FlowList& cur) {
    if (!HasPageContent(cur)) {
        cur.clear();
        Assistant_State().layout.open_page_flow_begin = static_cast<size_t>(-1);
        return;
    }
    const size_t begin = Assistant_State().layout.open_page_flow_begin == static_cast<size_t>(-1)
                             ? Assistant_State().layout.building_flow_fi
                             : Assistant_State().layout.open_page_flow_begin;
    Assistant_State().layout.pages.push_back(std::move(cur));
    Assistant_State().layout.page_flow_begin.push_back(begin);
    Assistant_State().layout.open_page_flow_begin = static_cast<size_t>(-1);
    cur.clear();
}

void PushPage(FlowList& cur, const PaginateCtx& ctx, lv_coord_t& y) {
    if (cur.empty()) {
        return;
    }
    CommitPage(cur);
    y = 0;
    if (ctx.in_bubble) {
        // 气泡跨页：续页无头像、顶部平口，左右边框延续
        FlowItem begin;
        begin.kind = FlowKind::BubbleBegin;
        begin.bubble_role = ctx.bubble_role;
        begin.bubble_cont = true;
        cur.push_back(std::move(begin));
        y += BubbleInsetV(ctx.bubble_role);
    }
    ReopenCards(cur, ctx, y);
}

int CardDepthBefore(size_t fi) {
    int d = 0;
    for (size_t i = 0; i < fi && i < Assistant_State().layout.flow.size(); ++i) {
        if (Assistant_State().layout.flow[i].kind == FlowKind::CardBegin) {
            ++d;
        } else if (Assistant_State().layout.flow[i].kind == FlowKind::CardEnd && d > 0) {
            --d;
        }
    }
    return d;
}

BubbleRole BubbleRoleBefore(size_t fi) {
    BubbleRole role = BubbleRole::kNone;
    const auto& flow = Assistant_State().layout.flow;
    for (size_t i = 0; i < fi && i < flow.size(); ++i) {
        if (flow[i].kind == FlowKind::BubbleBegin) {
            role = flow[i].bubble_role;
        } else if (flow[i].kind == FlowKind::BubbleEnd) {
            role = BubbleRole::kNone;
        }
    }
    return role;
}

// 气泡消息之间的节奏：同角色 10px，不同角色 24px，其余沿用 kBlockGap
lv_coord_t MsgGapHeight(size_t fi) {
    const auto& flow = Assistant_State().layout.flow;
    if (fi == 0 || fi >= flow.size()) {
        return kBlockGap;
    }
    const FlowItem& prev = flow[fi - 1];
    if (prev.kind == FlowKind::BubbleEnd) {
        if (fi + 1 < flow.size() && flow[fi + 1].kind == FlowKind::BubbleBegin) {
            return flow[fi + 1].bubble_role == prev.bubble_role ? kBubbleGapSame : kBubbleGapTurn;
        }
        return kBlockGap;
    }
    if (prev.kind == FlowKind::ResultCard && fi + 1 < flow.size() &&
        flow[fi + 1].kind == FlowKind::BubbleBegin && flow[fi + 1].bubble_role == BubbleRole::kUser) {
        return kBubbleGapTurn;
    }
    return kBlockGap;
}

// 把可折行文本块按行装进页面，保证不半行截断。first_page_out：本项首次入页的页码。
void PaginateTextLike(const FlowItem& item, FlowList& cur, lv_coord_t& y, lv_coord_t viewport_w, lv_coord_t viewport_h,
                      const PaginateCtx& ctx, int* first_page_out) {
    const lv_coord_t line_h = Assistant_FontLineHeight(Assistant_UiFont());
    ChatVector<ChatString> lines;
    ChatString full;
    if (item.kind == FlowKind::RichText) {
        full = SpansConcat(item.spans);
        WrapTextToLines(full, Assistant_UiFont(), Assistant_VariantLetterSpace(item.variant.c_str()), viewport_w,
                        lines);
    } else {
        full.assign(item.text.data(), item.text.size());
        WrapTextToLines(item.text, Assistant_FontFor(item.bold), Assistant_VariantLetterSpace(item.variant.c_str()),
                        viewport_w, lines);
    }

    const auto ranges = LineRanges(full, lines);

    const bool cache_yunxin = ctx.card_depth == 0 && !ctx.in_bubble && item.kind == FlowKind::RichText &&
                              item.spans.size() == 2 &&
                              item.spans[0].text == "AI：" &&
                              item.spans[1].text == Assistant_State().stream.yunxin_formatter.Text().c_str() &&
                              !Assistant_State().stream.yunxin_text.empty() &&
                              Assistant_State().layout.building_flow_fi + 1 == Assistant_State().layout.flow.size();
    if (cache_yunxin) {
        yunxin_cache.valid = true;
        yunxin_cache.flow_index = Assistant_State().layout.building_flow_fi;
        yunxin_cache.font = Assistant_UiFont();
        yunxin_cache.width = viewport_w;
        yunxin_cache.height = viewport_h;
        yunxin_cache.letter_space = Assistant_VariantLetterSpace(item.variant.c_str());
        yunxin_cache.line_height = line_h;
        yunxin_cache.text = full;
        yunxin_cache.ranges = ranges;
    }
    // 气泡内文本：给末尾闭合内边距预留空间，避免页面底部裁掉气泡下边框
    lv_coord_t page_limit = viewport_h;
    if (ctx.in_bubble) {
        page_limit -= BubbleInsetV(ctx.bubble_role);
        if (page_limit < line_h) {
            page_limit = line_h;
        }
    }
    size_t i = 0;
    while (i < lines.size()) {
        if (y + line_h > page_limit && !cur.empty()) {
            PushPage(cur, ctx, y);
        }
        if (cache_yunxin) {
            yunxin_cache.page = Assistant_State().layout.pages.size();
            yunxin_cache.page_first_line = i;
            yunxin_cache.page_prefix = cur;
            yunxin_cache.page_text_y = y;
            yunxin_cache.page_flow_begin = Assistant_State().layout.open_page_flow_begin;
            if (yunxin_cache.page_flow_begin == static_cast<size_t>(-1)) {
                yunxin_cache.page_flow_begin = yunxin_cache.flow_index;
            }
        }
        size_t take = 0;
        lv_coord_t used = 0;
        while (i + take < lines.size()) {
            if (y + used + line_h > page_limit) {
                break;
            }
            used += line_h;
            ++take;
        }
        if (take == 0) {
            take = 1;
            used = line_h;
        }

        FlowItem slice = item;
        if (item.kind == FlowKind::RichText) {
            const size_t b0 = ranges[i].first;
            const size_t b1 = ranges[i + take - 1].second;
            slice.spans = SliceSpans(item.spans, b0, b1);
            slice.text.clear();
        } else {
            const ChatString joined = JoinLines(lines, i, i + take);
            slice.text.assign(joined.data(), joined.size());
        }
        cur.push_back(std::move(slice));
        NotePageContent(Assistant_State().layout.building_flow_fi);
        if (first_page_out != nullptr && *first_page_out < 0) {
            *first_page_out = static_cast<int>(Assistant_State().layout.pages.size());
        }
        y += used;
        i += take;
        if (i < lines.size()) {
            PushPage(cur, ctx, y);
        }
    }
}

// 拆出循环体：避免 xtensa-gcc 在 Assistant_RebuildPages 的 lambda+CFG 上 ICE（fwprop1/try_forward_edges）
void EnsureRoom(FlowList& cur, lv_coord_t& y, const PaginateCtx& ctx, lv_coord_t vh, lv_coord_t need) {
    if (y + need > vh && !cur.empty()) {
        PushPage(cur, ctx, y);
    }
}

void MarkFlowFirstPage(size_t fi) {
    NotePageContent(fi);
    if (fi < Assistant_State().layout.flow_first_page.size() && Assistant_State().layout.flow_first_page[fi] < 0) {
        Assistant_State().layout.flow_first_page[fi] = static_cast<int>(Assistant_State().layout.pages.size());
    }
}

void AppendOneFlowItem(size_t fi, FlowList& cur, lv_coord_t& y, PaginateCtx& ctx, lv_coord_t vw, lv_coord_t vh) {
    Assistant_State().layout.building_flow_fi = fi;
    const auto& flow = Assistant_State().layout.flow;
    const FlowItem& item = flow[fi];
    if (item.kind == FlowKind::MsgGap) {
        if (!cur.empty()) {
            y += MsgGapHeight(fi);
        }
        return;
    }
    if (item.kind == FlowKind::BubbleBegin) {
        const lv_coord_t inset = BubbleInsetV(item.bubble_role);
        EnsureRoom(cur, y, ctx, vh, inset + Assistant_FontLineHeight(Assistant_UiFont()));
        MarkFlowFirstPage(fi);
        cur.push_back(item);
        ctx.in_bubble = true;
        ctx.bubble_role = item.bubble_role;
        y += inset;
        return;
    }
    if (item.kind == FlowKind::BubbleEnd) {
        MarkFlowFirstPage(fi);
        cur.push_back(item);
        ctx.in_bubble = false;
        ctx.bubble_role = BubbleRole::kNone;
        y += BubbleInsetV(item.bubble_role);
        return;
    }
    if (item.kind == FlowKind::CardBegin) {
        EnsureRoom(cur, y, ctx, vh, kCardPad + Assistant_FontLineHeight(Assistant_UiFont()));
        MarkFlowFirstPage(fi);
        cur.push_back(item);
        ++ctx.card_depth;
        y += kCardPad;
        return;
    }
    if (item.kind == FlowKind::CardEnd) {
        MarkFlowFirstPage(fi);
        cur.push_back(item);
        if (ctx.card_depth > 0) {
            --ctx.card_depth;
        }
        y += kCardPad;
        return;
    }
    if (IsTextLike(item.kind)) {
        const lv_coord_t eff_w = ctx.in_bubble ? BubbleInnerWidth(ctx.bubble_role, vw) : vw;
        PaginateTextLike(item, cur, y, eff_w, vh, ctx, &Assistant_State().layout.flow_first_page[fi]);
        const bool next_is_bubble_end = fi + 1 < flow.size() && flow[fi + 1].kind == FlowKind::BubbleEnd;
        if (!cur.empty() && !next_is_bubble_end) {
            y += kBlockGap;
        }
        return;
    }

    const lv_coord_t eff_w = ctx.in_bubble ? BubbleInnerWidth(ctx.bubble_role, vw) : vw;
    const lv_coord_t h = EstimateItemHeight(item, eff_w, vh);
    const lv_coord_t reserve = ctx.in_bubble ? BubbleInsetV(ctx.bubble_role) : 0;
    EnsureRoom(cur, y, ctx, vh, h + reserve);
    if (h + reserve > vh && !cur.empty()) {
        PushPage(cur, ctx, y);
    }
    MarkFlowFirstPage(fi);
    cur.push_back(item);
    y += h + kBlockGap;
}

int Assistant_RebuildPagesTail() try {
    Assistant_ResetYunxinPagination();
    if (Assistant_State().layout.pages.empty() ||
        Assistant_State().layout.page_flow_begin.size() != Assistant_State().layout.pages.size()) {
        Assistant_RebuildPages();
        return 0;
    }
    size_t fi0 = Assistant_State().layout.page_flow_begin.back();
    if (fi0 >= Assistant_State().layout.flow.size()) {
        Assistant_RebuildPages();
        return 0;
    }
    int page0 = static_cast<int>(Assistant_State().layout.pages.size()) - 1;
    // 末页若是长文续页，须退回到该 flow 项首次入页处再排
    if (fi0 < Assistant_State().layout.flow_first_page.size() && Assistant_State().layout.flow_first_page[fi0] >= 0 &&
        Assistant_State().layout.flow_first_page[fi0] < page0) {
        page0 = Assistant_State().layout.flow_first_page[fi0];
        fi0 = Assistant_State().layout.page_flow_begin[static_cast<size_t>(page0)];
    }
    if (page0 < 0 || static_cast<size_t>(page0) > Assistant_State().layout.pages.size() ||
        fi0 >= Assistant_State().layout.flow.size()) {
        Assistant_RebuildPages();
        return 0;
    }

    Assistant_State().layout.pages.resize(static_cast<size_t>(page0));
    Assistant_State().layout.page_flow_begin.resize(static_cast<size_t>(page0));
    Assistant_State().layout.open_page_flow_begin = static_cast<size_t>(-1);

    if (Assistant_State().layout.flow_first_page.size() < Assistant_State().layout.flow.size()) {
        Assistant_State().layout.flow_first_page.resize(Assistant_State().layout.flow.size(), -1);
    }
    for (size_t i = 0; i < Assistant_State().layout.flow_first_page.size(); ++i) {
        if (i >= fi0 || Assistant_State().layout.flow_first_page[i] >= page0) {
            Assistant_State().layout.flow_first_page[i] = -1;
        }
    }

    const lv_coord_t vw = ViewportWidth();
    const lv_coord_t vh = Assistant_State().layout.viewport_h > 0
                              ? Assistant_State().layout.viewport_h
                              : (LV_VER_RES - kFooterH - kPageIndicatorH - kContentPadY * 2);

    FlowList cur;
    lv_coord_t y = 0;
    PaginateCtx ctx;
    ctx.card_depth = CardDepthBefore(fi0);
    ctx.bubble_role = BubbleRoleBefore(fi0);
    ctx.in_bubble = ctx.bubble_role != BubbleRole::kNone;
    if (ctx.in_bubble) {
        FlowItem begin;
        begin.kind = FlowKind::BubbleBegin;
        begin.bubble_role = ctx.bubble_role;
        begin.bubble_cont = true;
        cur.push_back(std::move(begin));
        y += BubbleInsetV(ctx.bubble_role);
    }
    if (ctx.card_depth > 0) {
        ReopenCards(cur, ctx, y);
    }
    for (size_t fi = fi0; fi < Assistant_State().layout.flow.size(); ++fi) {
        AppendOneFlowItem(fi, cur, y, ctx, vw, vh);
    }
    CommitPage(cur);
    if (Assistant_State().layout.pages.empty()) {
        Assistant_State().layout.pages.push_back({});
        Assistant_State().layout.page_flow_begin.push_back(0);
        page0 = 0;
    }
    Assistant_ClampPageIndex();
    ESP_LOGD(TAG, "paginated tail flow=%u page=%d -> %u pages (flow=%u)", static_cast<unsigned>(fi0), page0,
             static_cast<unsigned>(Assistant_State().layout.pages.size()),
             static_cast<unsigned>(Assistant_State().layout.flow.size()));
    return page0;
} catch (const std::bad_alloc&) {
    Assistant_RebuildPages();
    return 0;
}

int Assistant_RebuildYunxinTextTail() try {
    auto& st = Assistant_State();
    auto& cache = yunxin_cache;
    const lv_coord_t vw = ViewportWidth();
    const lv_coord_t vh =
        st.layout.viewport_h > 0 ? st.layout.viewport_h : (LV_VER_RES - kFooterH - kPageIndicatorH - kContentPadY * 2);
    if (!cache.valid || st.layout.flow.empty() || cache.flow_index + 1 != st.layout.flow.size() ||
        cache.font != Assistant_UiFont() || cache.width != vw || cache.height != vh ||
        cache.line_height != Assistant_FontLineHeight(Assistant_UiFont()) || cache.page + 1 != st.layout.pages.size() ||
        st.layout.page_flow_begin.size() != st.layout.pages.size() || cache.ranges.empty()) {
        Assistant_RebuildPages();
        return 0;
    }
    const auto& item = st.layout.flow.back();
    const ChatString full = SpansConcat(item.spans);
    if (item.kind != FlowKind::RichText || item.spans.size() != 2 || item.spans[0].text != "AI：" ||
        cache.letter_space != Assistant_VariantLetterSpace(item.variant.c_str()) || full.size() < cache.text.size() ||
        full.compare(0, cache.text.size(), cache.text) != 0) {
        Assistant_RebuildPages();
        return 0;
    }
    // Only the final physical line can change on append. Previous glyph widths
    // and UTF-8 line/page boundaries stay valid.
    const size_t restart = cache.ranges.back().first;
    ChatVector<ChatString> tail_lines;
    WrapTextToLines(std::string_view(full).substr(restart), cache.font, cache.letter_space, vw, tail_lines);
    auto tail_ranges = LineRanges(full, tail_lines, restart);
    cache.ranges.pop_back();
    cache.ranges.insert(cache.ranges.end(), tail_ranges.begin(), tail_ranges.end());
    cache.text = full;

    // Retain completed pages verbatim; rebuild only the old final page and any
    // newly added pages, including any earlier messages sharing that final page.
    const int reflow_page = static_cast<int>(cache.page);
    st.layout.pages.resize(cache.page);
    st.layout.page_flow_begin.resize(cache.page);
    st.layout.building_flow_fi = cache.flow_index;
    st.layout.open_page_flow_begin = cache.page_flow_begin;
    FlowList cur = cache.page_prefix;
    lv_coord_t y = cache.page_text_y;
    size_t i = cache.page_first_line;
    const PaginateCtx ctx;
    while (i < cache.ranges.size()) {
        if (y + cache.line_height > vh && !cur.empty()) {
            PushPage(cur, ctx, y);
        }
        cache.page = st.layout.pages.size();
        cache.page_first_line = i;
        cache.page_prefix = cur;
        cache.page_text_y = y;
        cache.page_flow_begin = st.layout.open_page_flow_begin;
        if (cache.page_flow_begin == static_cast<size_t>(-1)) {
            cache.page_flow_begin = cache.flow_index;
        }
        size_t take = 0;
        lv_coord_t used = 0;
        while (i + take < cache.ranges.size() && y + used + cache.line_height <= vh) {
            used += cache.line_height;
            ++take;
        }
        if (take == 0) {
            take = 1;
            used = cache.line_height;
        }
        FlowItem slice = item;
        slice.spans = SliceSpans(item.spans, cache.ranges[i].first, cache.ranges[i + take - 1].second);
        slice.text.clear();
        cur.push_back(std::move(slice));
        NotePageContent(cache.flow_index);
        y += used;
        i += take;
        if (i < cache.ranges.size()) {
            PushPage(cur, ctx, y);
        }
    }
    CommitPage(cur);
    Assistant_ClampPageIndex();
    return reflow_page;
} catch (const std::bad_alloc&) {
    Assistant_RebuildPages();
    return 0;
}

void Assistant_ResetYunxinPagination() {
    yunxin_cache = AssistantPaginateYunxinPaginationCache{};
}

void Assistant_ClampPageIndex() {
    if (Assistant_State().layout.page_index >= static_cast<int>(Assistant_State().layout.pages.size())) {
        Assistant_State().layout.page_index = static_cast<int>(Assistant_State().layout.pages.size()) - 1;
    }
    if (Assistant_State().layout.page_index < 0) {
        Assistant_State().layout.page_index = 0;
    }
}

void Assistant_RebuildPages() try {
    Assistant_ResetYunxinPagination();
    Assistant_State().layout.pages.clear();
    Assistant_State().layout.page_flow_begin.clear();
    Assistant_State().layout.open_page_flow_begin = static_cast<size_t>(-1);
    Assistant_State().layout.flow_first_page.assign(Assistant_State().layout.flow.size(), -1);
    const lv_coord_t vw = ViewportWidth();
    const lv_coord_t vh = Assistant_State().layout.viewport_h > 0
                              ? Assistant_State().layout.viewport_h
                              : (LV_VER_RES - kFooterH - kPageIndicatorH - kContentPadY * 2);

    FlowList cur;
    lv_coord_t y = 0;
    PaginateCtx ctx;
    for (size_t fi = 0; fi < Assistant_State().layout.flow.size(); ++fi) {
        AppendOneFlowItem(fi, cur, y, ctx, vw, vh);
    }
    CommitPage(cur);
    if (Assistant_State().layout.pages.empty()) {
        Assistant_State().layout.pages.push_back({});
        Assistant_State().layout.page_flow_begin.push_back(0);
    }
    Assistant_ClampPageIndex();
    ESP_LOGD(TAG, "paginated %u pages (flow=%u, vw=%d vh=%d)",
             static_cast<unsigned>(Assistant_State().layout.pages.size()),
             static_cast<unsigned>(Assistant_State().layout.flow.size()), static_cast<int>(vw), static_cast<int>(vh));
} catch (const std::bad_alloc&) {
    Assistant_ResetYunxinPagination();
    Assistant_State().layout.pages.clear();
    Assistant_State().layout.page_flow_begin.clear();
    ESP_LOGW(TAG, "Pagination deferred: PSRAM exhausted");
}

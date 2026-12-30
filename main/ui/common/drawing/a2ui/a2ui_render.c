#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_check.h"
#include "esp_log.h"
#include "lvgl.h"
#include "assets/lang_app_store.h"
#include "a2ui_render.h"
#include "a2ui_image.h"
#include "a2ui_internal.h"
#include "a2ui_math.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/drawing/ui_theme.h"

#if !LV_USE_SPAN
#error "A2UI RichText needs CONFIG_LV_USE_SPAN=y (sdkconfig)"
#endif

static const char* TAG = "a2ui_render";

static const lv_font_t* s_font_regular;
static const lv_font_t* s_font_bold;
static const lv_font_t* s_font_caption;
static lv_obj_t* s_host; /* if set, updateComponents cleans this instead of active screen */
static lv_obj_t* s_root;

static lv_obj_t* render_parent(void) {
    if (s_host && lv_obj_is_valid(s_host)) {
        return s_host;
    }
#if LVGL_VERSION_MAJOR >= 9
    return lv_screen_active();
#else
    return lv_scr_act();
#endif
}

typedef struct {
    char id[32];
    lv_obj_t* obj;
    lv_obj_t* content_parent; /* 气泡等容器：子项挂到内层盒子；NULL 表示用 obj */
} a2ui_node_t;

#define A2UI_MAX_NODES 48
static a2ui_node_t s_nodes[A2UI_MAX_NODES];
static int s_node_count;

/* 气泡信息：attach_children 后统一收缩文字宽度与反白文字颜色 */
typedef struct {
    lv_obj_t* box;
    bool user;
    lv_coord_t inner_w;
} a2ui_bubble_t;

#define A2UI_MAX_BUBBLES 8
static a2ui_bubble_t s_bubbles[A2UI_MAX_BUBBLES];
static int s_bubble_count;

static void clear_nodes(void) {
    s_node_count = 0;
    memset(s_nodes, 0, sizeof(s_nodes));
    s_bubble_count = 0;
    memset(s_bubbles, 0, sizeof(s_bubbles));
}

static lv_obj_t* find_node(const char* id) {
    if (!id) {
        return NULL;
    }
    for (int i = 0; i < s_node_count; i++) {
        if (strcmp(s_nodes[i].id, id) == 0) {
            return s_nodes[i].obj;
        }
    }
    return NULL;
}

static void register_node_full(const char* id, lv_obj_t* obj, lv_obj_t* content_parent) {
    if (!id || !obj || s_node_count >= A2UI_MAX_NODES) {
        return;
    }
    strncpy(s_nodes[s_node_count].id, id, sizeof(s_nodes[s_node_count].id) - 1);
    s_nodes[s_node_count].obj = obj;
    s_nodes[s_node_count].content_parent = content_parent;
    s_node_count++;
}

static void register_node(const char* id, lv_obj_t* obj) {
    register_node_full(id, obj, NULL);
}

static lv_obj_t* find_content_parent(const char* id) {
    if (!id) {
        return NULL;
    }
    for (int i = 0; i < s_node_count; i++) {
        if (strcmp(s_nodes[i].id, id) == 0) {
            return s_nodes[i].content_parent ? s_nodes[i].content_parent : s_nodes[i].obj;
        }
    }
    return NULL;
}

static bool parse_bold(const cJSON* comp) {
    const cJSON* weight = cJSON_GetObjectItemCaseSensitive(comp, "weight");
    if (cJSON_IsString(weight) && weight->valuestring) {
        if (strcmp(weight->valuestring, "bold") == 0 || strcmp(weight->valuestring, "700") == 0) {
            return true;
        }
    }
    const cJSON* bold = cJSON_GetObjectItemCaseSensitive(comp, "bold");
    return cJSON_IsTrue(bold);
}

static void style_text(lv_obj_t* label, const char* variant, bool bold) {
    const lv_font_t* font = (bold && s_font_bold) ? s_font_bold : s_font_regular;
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_set_style_text_opa(label, LV_OPA_COVER, 0);

    int32_t letter_space = 0;
    if (variant && strcmp(variant, "title") == 0) {
        letter_space = 2;
    } else if (variant && strcmp(variant, "subtitle") == 0) {
        letter_space = 1;
    } else if (variant && strcmp(variant, "display") == 0) {
        letter_space = 3;
    }
    lv_obj_set_style_text_letter_space(label, letter_space, 0);
}

static lv_obj_t* create_text_obj(lv_obj_t* parent, const char* text, const char* variant, bool bold, bool full_width) {
    if (!text) {
        text = "";
    }
    if (!variant) {
        variant = "body";
    }

    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    style_text(label, variant, bold);
    if (full_width) {
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(label, lv_pct(100));
    }
    return label;
}

static int32_t variant_letter_space(const char* variant) {
    if (variant && strcmp(variant, "title") == 0) {
        return 2;
    }
    if (variant && strcmp(variant, "subtitle") == 0) {
        return 1;
    }
    if (variant && strcmp(variant, "display") == 0) {
        return 3;
    }
    return 0;
}

/** RichText: inline bold/normal spans that wrap like a paragraph (lv_spangroup). */
static lv_obj_t* create_rich_text(lv_obj_t* parent, const cJSON* comp) {
    const cJSON* variant = cJSON_GetObjectItemCaseSensitive(comp, "variant");
    const char* var = cJSON_IsString(variant) ? variant->valuestring : "body";
    int32_t letter_space = variant_letter_space(var);

    lv_obj_t* spans = lv_spangroup_create(parent);
    lv_obj_set_width(spans, lv_pct(100));
    lv_obj_set_height(spans, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(spans, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(spans, 0, 0);
    lv_obj_set_style_pad_all(spans, 0, 0);
    lv_spangroup_set_align(spans, LV_TEXT_ALIGN_LEFT);
    lv_spangroup_set_overflow(spans, LV_SPAN_OVERFLOW_CLIP);
    lv_spangroup_set_mode(spans, LV_SPAN_MODE_BREAK);

    const cJSON* arr = cJSON_GetObjectItemCaseSensitive(comp, "spans");
    if (cJSON_IsArray(arr)) {
        const cJSON* item;
        cJSON_ArrayForEach(item, arr) {
            if (!cJSON_IsObject(item)) {
                continue;
            }
            const cJSON* text = cJSON_GetObjectItemCaseSensitive(item, "text");
            if (!cJSON_IsString(text) || !text->valuestring) {
                continue;
            }
            lv_span_t* span = lv_spangroup_add_span(spans);
            lv_span_set_text(span, text->valuestring);
            lv_style_t* st = lv_span_get_style(span);
            bool bold = parse_bold(item);
            const lv_font_t* font = (bold && s_font_bold) ? s_font_bold : s_font_regular;
            lv_style_set_text_font(st, font);
            lv_style_set_text_opa(st, LV_OPA_COVER);
            lv_style_set_text_letter_space(st, letter_space);
        }
    }

    lv_spangroup_refresh(spans);
    return spans;
}

static void action_cb(lv_event_t* e) {
    const char* name = lv_event_get_user_data(e);
    if (!name) {
        return;
    }
    a2ui_dispatch_action(name);
}

static void free_action_name_cb(lv_event_t* e) {
    free(lv_event_get_user_data(e));
}

/* ---------- 对话气泡与结果卡 ---------- */

static void fill_rect_color(lv_layer_t* layer, lv_color_t color, int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
    if (x2 < x1 || y2 < y1) {
        return;
    }
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_color = color;
    dsc.bg_opa = LV_OPA_COVER;
    dsc.radius = 0;
    dsc.border_width = 0;
    lv_area_t area = {x1, y1, x2, y2};
    lv_draw_rect(layer, &dsc, &area);
}

/* 续页气泡：平口的一侧补成直角（AI 描边气泡同时补画直边） */
static void bubble_draw_cb(lv_event_t* e) {
    lv_obj_t* obj = lv_event_get_target(e);
    const uintptr_t flags = (uintptr_t)lv_obj_get_user_data(obj);
    const bool user = (flags & 1u) != 0;
    const bool flat_top = (flags & 2u) != 0;
    const bool flat_bottom = (flags & 4u) != 0;
    if ((flat_top && flat_bottom) || (!flat_top && !flat_bottom)) {
        return; /* 全平口：radius=0 已是直角；全圆角：无需修补 */
    }
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    const lv_coord_t r = 23; /* 22 圆角 + 1px 余量 */
    const lv_coord_t bw = 2;
    const lv_color_t bg = UiColorBackground();
    if (flat_top) {
        if (user) {
            fill_rect_color(layer, UiColorForeground(), a.x1, a.y1, a.x1 + r, a.y1 + r);
            fill_rect_color(layer, UiColorForeground(), a.x2 - r, a.y1, a.x2, a.y1 + r);
        } else {
            fill_rect_color(layer, bg, a.x1, a.y1, a.x1 + r, a.y1 + r);
            fill_rect_color(layer, bg, a.x2 - r, a.y1, a.x2, a.y1 + r);
            fill_rect_color(layer, UiColorForeground(), a.x1, a.y1, a.x2, a.y1 + bw - 1);
            fill_rect_color(layer, UiColorForeground(), a.x1, a.y1, a.x1 + bw - 1, a.y2 - r);
            fill_rect_color(layer, UiColorForeground(), a.x2 - bw + 1, a.y1, a.x2, a.y2 - r);
        }
    } else {
        if (user) {
            fill_rect_color(layer, UiColorForeground(), a.x1, a.y2 - r, a.x1 + r, a.y2);
            fill_rect_color(layer, UiColorForeground(), a.x2 - r, a.y2 - r, a.x2, a.y2);
        } else {
            fill_rect_color(layer, bg, a.x1, a.y2 - r, a.x1 + r, a.y2);
            fill_rect_color(layer, bg, a.x2 - r, a.y2 - r, a.x2, a.y2);
            fill_rect_color(layer, UiColorForeground(), a.x1, a.y2 - bw + 1, a.x2, a.y2);
            fill_rect_color(layer, UiColorForeground(), a.x1, a.y1 + r, a.x1 + bw - 1, a.y2);
            fill_rect_color(layer, UiColorForeground(), a.x2 - bw + 1, a.y1 + r, a.x2, a.y2);
        }
    }
}

/* 结果卡「已完成」圆标内的白色对勾 */
static void result_card_check_cb(lv_event_t* e) {
    lv_obj_t* obj = lv_event_get_target(e);
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    const int32_t cx = (a.x1 + a.x2) / 2;
    const int32_t cy = (a.y1 + a.y2) / 2;
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = UiColorBackground();
    line.width = 3;
    line.round_start = 1;
    line.round_end = 1;
    line.p1.x = cx - 9;
    line.p1.y = cy + 0;
    line.p2.x = cx - 2;
    line.p2.y = cy + 7;
    lv_draw_line(layer, &line);
    line.p1.x = cx - 2;
    line.p1.y = cy + 7;
    line.p2.x = cx + 10;
    line.p2.y = cy - 8;
    lv_draw_line(layer, &line);
}

static void finalize_bubbles(void) {
    for (int i = 0; i < s_bubble_count; i++) {
        const a2ui_bubble_t* b = &s_bubbles[i];
        if (!b->box || !lv_obj_is_valid(b->box)) {
            continue;
        }
        const uint32_t n = lv_obj_get_child_count(b->box);
        for (uint32_t j = 0; j < n; j++) {
            lv_obj_t* child = lv_obj_get_child(b->box, j);
            if (child == NULL) {
                continue;
            }
            if (lv_obj_check_type(child, &lv_label_class)) {
                const char* text = lv_label_get_text(child);
                const lv_font_t* font = lv_obj_get_style_text_font(child, LV_PART_MAIN);
                const int32_t ls = lv_obj_get_style_text_letter_space(child, LV_PART_MAIN);
                lv_point_t sz = {0, 0};
                lv_text_get_size(&sz, text ? text : "", font, ls, 0, b->inner_w, LV_TEXT_FLAG_NONE);
                lv_coord_t w = (lv_coord_t)sz.x;
                if (w < 1) {
                    w = 1;
                }
                if (w > b->inner_w) {
                    w = b->inner_w;
                }
                lv_obj_set_width(child, w);
                lv_obj_set_height(child, LV_SIZE_CONTENT);
                lv_label_set_long_mode(child, LV_LABEL_LONG_WRAP);
                if (b->user) {
                    lv_obj_set_style_text_color(child, UiColorBackground(), 0);
                    lv_obj_set_style_text_opa(child, LV_OPA_COVER, 0);
                }
            } else if (lv_obj_check_type(child, &lv_spangroup_class)) {
                lv_obj_set_width(child, b->inner_w);
                lv_obj_set_height(child, LV_SIZE_CONTENT);
                if (b->user) {
                    const uint32_t spans = lv_spangroup_get_span_count(child);
                    for (uint32_t k = 0; k < spans; k++) {
                        lv_span_t* span = lv_spangroup_get_child(child, (int32_t)k);
                        if (span) {
                            lv_style_set_text_color(lv_span_get_style(span), UiColorBackground());
                        }
                    }
                    lv_spangroup_refresh(child);
                }
            }
        }
    }
}

static lv_obj_t* create_component(lv_obj_t* parent, const cJSON* comp) {
    const cJSON* id_j = cJSON_GetObjectItemCaseSensitive(comp, "id");
    const cJSON* type_j = cJSON_GetObjectItemCaseSensitive(comp, "component");
    if (!cJSON_IsString(id_j) || !cJSON_IsString(type_j)) {
        return NULL;
    }
    const char* id = id_j->valuestring;
    const char* type = type_j->valuestring;

    lv_obj_t* obj = NULL;

    if (strcmp(type, "Column") == 0 || strcmp(type, "Row") == 0) {
        obj = lv_obj_create(parent);
        lv_obj_remove_style_all(obj);
        lv_obj_set_width(obj, lv_pct(100));
        lv_obj_set_height(obj, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(obj, strcmp(type, "Row") == 0 ? LV_FLEX_FLOW_ROW : LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_column(obj, 8, 0);
        lv_obj_set_style_pad_row(obj, 8, 0);
        const cJSON* gap = cJSON_GetObjectItemCaseSensitive(comp, "gap");
        if (cJSON_IsNumber(gap)) {
            lv_obj_set_style_pad_row(obj, gap->valueint, 0);
            lv_obj_set_style_pad_column(obj, gap->valueint, 0);
        }
        const cJSON* pad = cJSON_GetObjectItemCaseSensitive(comp, "padding");
        if (cJSON_IsNumber(pad)) {
            lv_obj_set_style_pad_all(obj, pad->valueint, 0);
        }
        const cJSON* align = cJSON_GetObjectItemCaseSensitive(comp, "align");
        if (cJSON_IsString(align) && align->valuestring && strcmp(align->valuestring, "center") == 0) {
            lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        }
    } else if (strcmp(type, "Card") == 0) {
        obj = lv_obj_create(parent);
        lv_obj_set_width(obj, lv_pct(100));
        lv_obj_set_height(obj, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(obj, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(obj, UiColorForeground(), 0);
        lv_obj_set_style_border_width(obj, 2, 0);
        lv_obj_set_style_radius(obj, 8, 0);
        lv_obj_set_style_pad_all(obj, 12, 0);
        lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_COLUMN);
        const cJSON* pad = cJSON_GetObjectItemCaseSensitive(comp, "padding");
        if (cJSON_IsNumber(pad)) {
            lv_obj_set_style_pad_all(obj, pad->valueint, 0);
        }
    } else if (strcmp(type, "Bubble") == 0) {
        const cJSON* role_j = cJSON_GetObjectItemCaseSensitive(comp, "role");
        const bool user = cJSON_IsString(role_j) && role_j->valuestring && strcmp(role_j->valuestring, "user") == 0;
        const bool cont = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(comp, "cont"));
        const bool open = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(comp, "open"));

        lv_obj_t* outer = lv_obj_create(parent);
        lv_obj_remove_style_all(outer);
        lv_obj_set_width(outer, lv_pct(100));
        lv_obj_set_height(outer, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(outer, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(outer, user ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_column(outer, 12, 0);
        lv_obj_set_style_pad_all(outer, 0, 0);
        lv_obj_clear_flag(outer, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(outer, LV_OBJ_FLAG_SCROLLABLE);

        const lv_coord_t host_w = lv_obj_get_content_width(parent);
        lv_coord_t max_outer = user ? 524 : 518;
        if (host_w > 0) {
            lv_coord_t avail = user ? host_w : host_w - 56;
            if (avail < 120) {
                avail = 120;
            }
            if (max_outer > avail) {
                max_outer = avail;
            }
        }
        const lv_coord_t pad_h = user ? 22 : 24;
        const lv_coord_t pad_v = user ? 16 : 18;
        const lv_coord_t border = user ? 0 : 2;
        const lv_coord_t inner_w = max_outer - 2 * (pad_h + border);

        if (!user && !cont) {
            lv_obj_t* avatar = lv_obj_create(outer);
            lv_obj_remove_style_all(avatar);
            lv_obj_set_size(avatar, 44, 44);
            lv_obj_set_style_radius(avatar, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(avatar, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(avatar, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(avatar, 0, 0);
            lv_obj_set_style_margin_top(avatar, 2, 0);
            lv_obj_clear_flag(avatar, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_clear_flag(avatar, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_t* av = lv_label_create(avatar);
            lv_label_set_text(av, "AI");
            lv_obj_set_style_text_font(av, s_font_caption, 0);
            lv_obj_set_style_text_color(av, UiColorBackground(), 0);
            lv_obj_set_style_text_opa(av, LV_OPA_COVER, 0);
            lv_obj_center(av);
        }

        lv_obj_t* box = lv_obj_create(outer);
        lv_obj_remove_style_all(box);
        lv_obj_set_width(box, LV_SIZE_CONTENT);
        lv_obj_set_height(box, LV_SIZE_CONTENT);
        lv_obj_set_style_max_width(box, max_outer, 0);
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(box, 12, 0);
        lv_obj_set_style_pad_hor(box, pad_h, 0);
        lv_obj_set_style_pad_ver(box, pad_v, 0);
        if (user) {
            lv_obj_set_style_bg_color(box, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(box, 0, 0);
        } else {
            lv_obj_set_style_bg_color(box, UiColorBackground(), 0);
            lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(box, UiColorForeground(), 0);
            lv_obj_set_style_border_width(box, 2, 0);
            lv_obj_set_style_border_opa(box, LV_OPA_COVER, 0);
        }
        lv_obj_set_style_radius(box, (cont && open) ? 0 : 22, 0);
        lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
        if (cont || open) {
            const uintptr_t flags = (user ? 1u : 0u) | (cont ? 2u : 0u) | (open ? 4u : 0u);
            lv_obj_set_user_data(box, (void*)flags);
            lv_obj_add_event_cb(box, bubble_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
        }
        if (s_bubble_count < A2UI_MAX_BUBBLES) {
            s_bubbles[s_bubble_count].box = box;
            s_bubbles[s_bubble_count].user = user;
            s_bubbles[s_bubble_count].inner_w = inner_w > 32 ? inner_w : 32;
            s_bubble_count++;
        }
        register_node_full(id, outer, box);
        return outer;
    } else if (strcmp(type, "ResultCard") == 0) {
        const cJSON* icon_j = cJSON_GetObjectItemCaseSensitive(comp, "icon");
        const bool done = cJSON_IsString(icon_j) && icon_j->valuestring && strcmp(icon_j->valuestring, "done") == 0;
        const cJSON* title_j = cJSON_GetObjectItemCaseSensitive(comp, "title");
        const cJSON* sub_j = cJSON_GetObjectItemCaseSensitive(comp, "subtitle");
        const cJSON* badge_j = cJSON_GetObjectItemCaseSensitive(comp, "badge");

        lv_obj_t* wrap = lv_obj_create(parent);
        lv_obj_remove_style_all(wrap);
        lv_obj_set_width(wrap, lv_pct(100));
        lv_obj_set_height(wrap, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_left(wrap, 56, 0);
        lv_obj_clear_flag(wrap, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(wrap, LV_OBJ_FLAG_SCROLLABLE);

        const lv_coord_t host_w = lv_obj_get_content_width(parent);
        lv_coord_t card_w = 474;
        if (host_w > 0 && card_w > host_w - 56) {
            card_w = host_w - 56;
        }
        if (card_w < 120) {
            card_w = 120;
        }

        lv_obj_t* card = lv_obj_create(wrap);
        lv_obj_remove_style_all(card);
        lv_obj_set_width(card, card_w);
        lv_obj_set_height(card, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(card, UiColorForeground(), 0);
        lv_obj_set_style_border_width(card, 2, 0);
        lv_obj_set_style_border_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(card, 18, 0);
        lv_obj_set_style_pad_hor(card, 20, 0);
        lv_obj_set_style_pad_ver(card, 16, 0);
        lv_obj_set_style_pad_column(card, 16, 0);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t* ring = lv_obj_create(card);
        lv_obj_remove_style_all(ring);
        lv_obj_set_size(ring, 38, 38);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
        lv_obj_clear_flag(ring, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(ring, LV_OBJ_FLAG_SCROLLABLE);
        if (done) {
            lv_obj_set_style_bg_color(ring, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(ring, LV_OPA_COVER, 0);
            lv_obj_add_event_cb(ring, result_card_check_cb, LV_EVENT_DRAW_MAIN, NULL);
        } else {
            lv_obj_set_style_border_color(ring, UiColorForeground(), 0);
            lv_obj_set_style_border_width(ring, 3, 0);
            lv_obj_set_style_border_opa(ring, LV_OPA_COVER, 0);
        }

        lv_obj_t* col = lv_obj_create(card);
        lv_obj_remove_style_all(col);
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_width(col, lv_pct(100));
        lv_obj_set_height(col, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(col, 5, 0);
        lv_obj_clear_flag(col, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t* title = lv_label_create(col);
        lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
        lv_obj_set_width(title, lv_pct(100));
        lv_obj_set_style_text_font(title, s_font_bold, 0);
        lv_obj_set_style_text_color(title, UiColorForeground(), 0);
        lv_obj_set_style_text_opa(title, LV_OPA_COVER, 0);
        lv_label_set_text(title, cJSON_IsString(title_j) ? title_j->valuestring : "");
        if (cJSON_IsString(sub_j) && sub_j->valuestring[0]) {
            lv_obj_t* sub = lv_label_create(col);
            lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);
            lv_obj_set_width(sub, lv_pct(100));
            lv_obj_set_style_text_font(sub, s_font_caption, 0);
            lv_obj_set_style_text_color(sub, UiColorForeground(), 0);
            lv_obj_set_style_text_opa(sub, LV_OPA_COVER, 0);
            lv_label_set_text(sub, sub_j->valuestring);
        }
        if (cJSON_IsString(badge_j) && badge_j->valuestring[0]) {
            lv_obj_t* chip = lv_label_create(card);
            lv_label_set_text(chip, badge_j->valuestring);
            lv_obj_set_style_text_font(chip, s_font_caption, 0);
            lv_obj_set_style_text_color(chip, UiColorForeground(), 0);
            lv_obj_set_style_text_opa(chip, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(chip, UiColorForeground(), 0);
            lv_obj_set_style_border_width(chip, 2, 0);
            lv_obj_set_style_border_opa(chip, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(chip, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_pad_hor(chip, 12, 0);
            lv_obj_set_style_pad_ver(chip, 4, 0);
            lv_obj_set_style_pad_top(chip, 2, 0);
        }

        register_node(id, wrap);
        return wrap;
    } else if (strcmp(type, "Text") == 0) {
        const cJSON* text = cJSON_GetObjectItemCaseSensitive(comp, "text");
        const cJSON* variant = cJSON_GetObjectItemCaseSensitive(comp, "variant");
        const cJSON* wrap = cJSON_GetObjectItemCaseSensitive(comp, "wrap");
        const char* var = cJSON_IsString(variant) ? variant->valuestring : "body";
        bool full_width = !cJSON_IsFalse(wrap);
        obj = create_text_obj(parent, cJSON_IsString(text) ? text->valuestring : "", var, parse_bold(comp), full_width);
    } else if (strcmp(type, "RichText") == 0) {
        obj = create_rich_text(parent, comp);
    } else if (strcmp(type, "Math") == 0 || strcmp(type, "Formula") == 0) {
        const cJSON* latex_j = cJSON_GetObjectItemCaseSensitive(comp, "latex");
        if (!cJSON_IsString(latex_j) || !latex_j->valuestring) {
            latex_j = cJSON_GetObjectItemCaseSensitive(comp, "text");
        }
        const cJSON* disp_j = cJSON_GetObjectItemCaseSensitive(comp, "display");
        bool display = cJSON_IsTrue(disp_j) ||
                       (cJSON_IsString(disp_j) && disp_j->valuestring && strcmp(disp_j->valuestring, "true") == 0);
        const cJSON* w_j = cJSON_GetObjectItemCaseSensitive(comp, "width");
        int max_w = cJSON_IsNumber(w_j) ? w_j->valueint : 440;
        const char* latex = cJSON_IsString(latex_j) ? latex_j->valuestring : "";
        obj = a2ui_math_create(parent, latex, display, max_w);
        if (obj) {
            lv_obj_set_width(obj, LV_SIZE_CONTENT);
            lv_obj_set_style_pad_ver(obj, 4, 0);
        }
    } else if (strcmp(type, "Image") == 0) {
        obj = lv_image_create(parent);
        /* 透明底：占位勿盖白底；像素由 a2ui_image 以 L8 填入（I1 直显本板不可用） */
        lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
        const cJSON* border = cJSON_GetObjectItemCaseSensitive(comp, "border");
        bool show_border = !cJSON_IsFalse(border);
        if (show_border) {
            lv_obj_set_style_border_color(obj, UiColorForeground(), 0);
            lv_obj_set_style_border_width(obj, 2, 0);
        } else {
            lv_obj_set_style_border_width(obj, 0, 0);
        }
        lv_obj_set_style_pad_all(obj, 0, 0);

        const cJSON* w_j = cJSON_GetObjectItemCaseSensitive(comp, "width");
        const cJSON* h_j = cJSON_GetObjectItemCaseSensitive(comp, "height");
        int max_w = cJSON_IsNumber(w_j) ? w_j->valueint : 440;
        int max_h = cJSON_IsNumber(h_j) ? h_j->valueint : 280;
        if (max_w <= 0) {
            max_w = 440;
        }
        if (max_h <= 0) {
            max_h = 280;
        }
        lv_obj_set_size(obj, max_w, max_h);

        const cJSON* url = cJSON_GetObjectItemCaseSensitive(comp, "url");
        if (cJSON_IsString(url) && url->valuestring && url->valuestring[0]) {
            a2ui_image_load_async(obj, url->valuestring, max_w, max_h);
        } else {
            ESP_LOGW(TAG, "Image missing url");
        }
    } else if (strcmp(type, "Header") == 0) {
        obj = lv_obj_create(parent);
        lv_obj_remove_style_all(obj);
        lv_obj_set_width(obj, lv_pct(100));
        lv_obj_set_height(obj, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_bottom(obj, 10, 0);
        lv_obj_set_style_border_side(obj, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(obj, 2, 0);
        lv_obj_set_style_border_color(obj, UiColorForeground(), 0);

        const cJSON* title = cJSON_GetObjectItemCaseSensitive(comp, "title");
        const cJSON* subtitle = cJSON_GetObjectItemCaseSensitive(comp, "subtitle");
        create_text_obj(obj, cJSON_IsString(title) ? title->valuestring : "", "title", parse_bold(comp), true);
        if (cJSON_IsString(subtitle) && subtitle->valuestring[0]) {
            create_text_obj(obj, subtitle->valuestring, "caption", false, true);
        }
    } else if (strcmp(type, "Badge") == 0) {
        obj = lv_obj_create(parent);
        lv_obj_set_height(obj, LV_SIZE_CONTENT);
        lv_obj_set_width(obj, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(obj, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(obj, UiColorForeground(), 0);
        lv_obj_set_style_border_width(obj, 2, 0);
        lv_obj_set_style_radius(obj, 6, 0);
        lv_obj_set_style_pad_hor(obj, 10, 0);
        lv_obj_set_style_pad_ver(obj, 4, 0);

        const cJSON* text = cJSON_GetObjectItemCaseSensitive(comp, "text");
        create_text_obj(obj, cJSON_IsString(text) ? text->valuestring : "", "caption", parse_bold(comp), false);
    } else if (strcmp(type, "ListItem") == 0) {
        obj = lv_obj_create(parent);
        lv_obj_set_width(obj, lv_pct(100));
        lv_obj_set_height(obj, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(obj, UiColorForeground(), 0);
        lv_obj_set_style_border_width(obj, 2, 0);
        lv_obj_set_style_radius(obj, 6, 0);
        lv_obj_set_style_pad_all(obj, 10, 0);
        lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(obj, 10, 0);

        const cJSON* done = cJSON_GetObjectItemCaseSensitive(comp, "done");
        bool is_done = cJSON_IsTrue(done);
        lv_obj_t* mark = lv_label_create(obj);
        lv_label_set_text(mark, is_done ? "[x]" : "[ ]");
        style_text(mark, "body", false);

        lv_obj_t* col = lv_obj_create(obj);
        lv_obj_remove_style_all(col);
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_width(col, lv_pct(100));
        lv_obj_set_height(col, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(col, 2, 0);

        const cJSON* text = cJSON_GetObjectItemCaseSensitive(comp, "text");
        const cJSON* hint = cJSON_GetObjectItemCaseSensitive(comp, "hint");
        create_text_obj(col, cJSON_IsString(text) ? text->valuestring : "", "body", !is_done && parse_bold(comp), true);
        if (cJSON_IsString(hint) && hint->valuestring[0]) {
            create_text_obj(col, hint->valuestring, "caption", false, true);
        }
    } else if (strcmp(type, "Progress") == 0) {
        obj = lv_obj_create(parent);
        lv_obj_remove_style_all(obj);
        lv_obj_set_width(obj, lv_pct(100));
        lv_obj_set_height(obj, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(obj, 6, 0);

        const cJSON* label_j = cJSON_GetObjectItemCaseSensitive(comp, "label");
        const cJSON* value_j = cJSON_GetObjectItemCaseSensitive(comp, "value");
        int pct = cJSON_IsNumber(value_j) ? value_j->valueint : 0;
        if (pct < 0) {
            pct = 0;
        }
        if (pct > 100) {
            pct = 100;
        }

        if (cJSON_IsString(label_j) && label_j->valuestring[0]) {
            char buf[64];
            snprintf(buf, sizeof(buf), "%s  %d%%", label_j->valuestring, pct);
            create_text_obj(obj, buf, "caption", false, true);
        }

        lv_obj_t* track = lv_obj_create(obj);
        lv_obj_set_size(track, lv_pct(100), 18);
        lv_obj_set_style_bg_color(track, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(track, UiColorForeground(), 0);
        lv_obj_set_style_border_width(track, 2, 0);
        lv_obj_set_style_radius(track, 4, 0);
        lv_obj_set_style_pad_all(track, 2, 0);

        lv_obj_t* fill = lv_obj_create(track);
        if (pct <= 0) {
            lv_obj_set_size(fill, 0, lv_pct(100));
        } else {
            lv_obj_set_size(fill, lv_pct(pct), lv_pct(100));
        }
        lv_obj_set_style_bg_color(fill, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(fill, 0, 0);
        lv_obj_set_style_radius(fill, 2, 0);
        lv_obj_align(fill, LV_ALIGN_LEFT_MID, 0, 0);
    } else if (strcmp(type, "Button") == 0) {
        obj = lv_button_create(parent);
        lv_obj_set_width(obj, lv_pct(100));
        lv_obj_set_height(obj, 56);
        lv_obj_set_style_bg_color(obj, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(obj, UiColorForeground(), 0);
        lv_obj_set_style_border_width(obj, 2, 0);
        lv_obj_set_style_radius(obj, 8, 0);

        const cJSON* text = cJSON_GetObjectItemCaseSensitive(comp, "text");
        lv_obj_t* label = lv_label_create(obj);
        lv_label_set_text(label, cJSON_IsString(text) ? text->valuestring : LangString_STORE_CONFIRM);
        style_text(label, "body", parse_bold(comp));
        lv_obj_center(label);

        const cJSON* action = cJSON_GetObjectItemCaseSensitive(comp, "action");
        const cJSON* aname = action ? cJSON_GetObjectItemCaseSensitive(action, "name") : NULL;
        if (cJSON_IsString(aname) && aname->valuestring) {
            char* name_copy = strdup(aname->valuestring);
            if (name_copy != NULL) {
                HapticAttachClick(obj);
                lv_obj_add_event_cb(obj, action_cb, LV_EVENT_CLICKED, name_copy);
                lv_obj_add_event_cb(obj, free_action_name_cb, LV_EVENT_DELETE, name_copy);
            }
        }
    } else if (strcmp(type, "Divider") == 0) {
        obj = lv_obj_create(parent);
        lv_obj_remove_style_all(obj);
        lv_obj_set_size(obj, lv_pct(100), 2);
        lv_obj_set_style_bg_color(obj, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    } else if (strcmp(type, "Spacer") == 0) {
        obj = lv_obj_create(parent);
        lv_obj_remove_style_all(obj);
        const cJSON* h = cJSON_GetObjectItemCaseSensitive(comp, "height");
        lv_obj_set_size(obj, lv_pct(100), cJSON_IsNumber(h) ? h->valueint : 16);
    } else if (strcmp(type, "Status") == 0) {
        obj = lv_obj_create(parent);
        lv_obj_remove_style_all(obj);
        lv_obj_set_width(obj, lv_pct(100));
        lv_obj_set_height(obj, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        const cJSON* label = cJSON_GetObjectItemCaseSensitive(comp, "label");
        const cJSON* value = cJSON_GetObjectItemCaseSensitive(comp, "value");
        create_text_obj(obj, cJSON_IsString(label) ? label->valuestring : "", "caption", false, false);
        create_text_obj(obj, cJSON_IsString(value) ? value->valuestring : "", "body", parse_bold(comp), false);
    } else {
        ESP_LOGW(TAG, "unsupported component skipped");
        return NULL;
    }

    register_node(id, obj);
    return obj;
}

static void attach_children(const cJSON* components) {
    const cJSON* comp;
    cJSON_ArrayForEach(comp, components) {
        const cJSON* id_j = cJSON_GetObjectItemCaseSensitive(comp, "id");
        if (!cJSON_IsString(id_j)) {
            continue;
        }
        lv_obj_t* parent_obj = find_content_parent(id_j->valuestring);
        if (!parent_obj) {
            continue;
        }

        const cJSON* children = cJSON_GetObjectItemCaseSensitive(comp, "children");
        if (cJSON_IsArray(children)) {
            const cJSON* cid;
            cJSON_ArrayForEach(cid, children) {
                if (!cJSON_IsString(cid)) {
                    continue;
                }
                lv_obj_t* child = find_node(cid->valuestring);
                if (child && lv_obj_get_parent(child) != parent_obj) {
                    lv_obj_set_parent(child, parent_obj);
                }
            }
        }

        const cJSON* child_one = cJSON_GetObjectItemCaseSensitive(comp, "child");
        if (cJSON_IsString(child_one)) {
            lv_obj_t* child = find_node(child_one->valuestring);
            if (child && lv_obj_get_parent(child) != parent_obj) {
                lv_obj_set_parent(child, parent_obj);
            }
        }
    }
}

static esp_err_t handle_update_components(const cJSON* body) {
    const cJSON* comps = cJSON_GetObjectItemCaseSensitive(body, "components");
    if (!cJSON_IsArray(comps)) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Caller already holds LVGL lock (e.g. DisplayLockGuard). Do not re-lock or refresh_now. */
    lv_obj_t* parent = render_parent();
    if (!parent) {
        return ESP_ERR_INVALID_STATE;
    }

    /*
     * Lifecycle under LVGL lock (worker blocks on same lock in apply_image):
     *   abort → destroy objs → free pixels → create → load_async
     */
    a2ui_image_abort_loads();
    lv_obj_clean(parent);
    clear_nodes();
    a2ui_image_clear();

    lv_obj_set_style_bg_color(parent, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);

    /* First pass: create all nodes under host/screen */
    const cJSON* comp;
    cJSON_ArrayForEach(comp, comps) {
        create_component(parent, comp);
    }
    attach_children(comps);
    finalize_bubbles();

    const cJSON* root = cJSON_GetObjectItemCaseSensitive(body, "root");
    if (cJSON_IsString(root)) {
        s_root = find_node(root->valuestring);
        if (s_root) {
            /* 高度随内容，避免长文被 100% 视口裁切 */
            lv_obj_set_width(s_root, lv_pct(100));
            lv_obj_set_height(s_root, LV_SIZE_CONTENT);
        }
    }

    return ESP_OK;
}

void a2ui_render_init(lv_display_t* disp, const lv_font_t* font_regular, const lv_font_t* font_bold,
                      const lv_font_t* font_caption) {
    s_font_regular = font_regular;
    s_font_bold = font_bold ? font_bold : font_regular;
    s_font_caption = font_caption ? font_caption : font_regular;
    s_host = NULL;
    a2ui_image_set_disp(disp);
}

void a2ui_render_set_host(lv_obj_t* host) {
    s_host = host;
}

esp_err_t a2ui_render_handle_json(const char* json) {
    ESP_RETURN_ON_FALSE(json, ESP_ERR_INVALID_ARG, TAG, "null json");
    cJSON* root = cJSON_Parse(json);
    ESP_RETURN_ON_FALSE(root, ESP_ERR_INVALID_ARG, TAG, "parse fail");

    esp_err_t ret = ESP_ERR_INVALID_ARG;
    const cJSON* body = cJSON_GetObjectItemCaseSensitive(root, "updateComponents");
    if (cJSON_IsObject(body)) {
        ret = handle_update_components(body);
    }

    cJSON_Delete(root);
    return ret;
}

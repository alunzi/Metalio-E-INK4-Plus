#include "business/conversation/conversation_presentation.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"

// assistant_ingest.cc — split from assistant_screen.cc
#include <cstring>
#include <string>
#include <cJSON.h>
#include <esp_log.h>
#include "ui/apps/assistant/assistant_ingest.h"
#include "ui/apps/assistant/assistant_flow.h"
#include "ui/apps/assistant/assistant_screen.h"
#include "ui/apps/assistant/assistant_screen_priv.h"
#include "boards/common/board/board.h"
#include "business/conversation/assistant_chat_store.h"
#include "business/conversation/chat_cloud.h"
#include "ui/common/drawing/display.h"

bool ParseBold(const cJSON* comp) {
    const cJSON* weight = cJSON_GetObjectItemCaseSensitive(comp, "weight");
    if (cJSON_IsString(weight) && weight->valuestring) {
        if (std::strcmp(weight->valuestring, "bold") == 0 || std::strcmp(weight->valuestring, "700") == 0) {
            return true;
        }
    }
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(comp, "bold"));
}

cJSON* FindComponentById(cJSON* comps, const char* id) {
    if (!cJSON_IsArray(comps) || id == nullptr) {
        return nullptr;
    }
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, comps) {
        if (!cJSON_IsObject(item)) {
            continue;
        }
        const cJSON* id_j = cJSON_GetObjectItemCaseSensitive(item, "id");
        if (cJSON_IsString(id_j) && id_j->valuestring && std::strcmp(id_j->valuestring, id) == 0) {
            return const_cast<cJSON*>(item);
        }
    }
    return nullptr;
}

bool ParseAlignCenter(const cJSON* comp) {
    const cJSON* align = cJSON_GetObjectItemCaseSensitive(comp, "align");
    return cJSON_IsString(align) && align->valuestring && std::strcmp(align->valuestring, "center") == 0;
}

void WalkToFlow(cJSON* comps, cJSON* comp, FlowList& out, bool parent_center = false,
                BubbleRole bubble_role = BubbleRole::kNone) {
    if (!cJSON_IsObject(comp)) {
        return;
    }
    const cJSON* type_j = cJSON_GetObjectItemCaseSensitive(comp, "component");
    if (!cJSON_IsString(type_j) || type_j->valuestring == nullptr) {
        return;
    }
    const char* type = type_j->valuestring;
    FlowItem item;

    if (std::strcmp(type, "Column") == 0 || std::strcmp(type, "Row") == 0) {
        const bool center = parent_center || ParseAlignCenter(comp);
        const cJSON* children = cJSON_GetObjectItemCaseSensitive(comp, "children");
        if (cJSON_IsArray(children)) {
            const cJSON* cid = nullptr;
            cJSON_ArrayForEach(cid, children) {
                if (cJSON_IsString(cid) && cid->valuestring) {
                    WalkToFlow(comps, FindComponentById(comps, cid->valuestring), out, center, bubble_role);
                }
            }
        }
        const cJSON* child_one = cJSON_GetObjectItemCaseSensitive(comp, "child");
        if (cJSON_IsString(child_one) && child_one->valuestring) {
            WalkToFlow(comps, FindComponentById(comps, child_one->valuestring), out, center, bubble_role);
        }
        return;
    }

    if (std::strcmp(type, "Bubble") == 0) {
        const cJSON* role_j = cJSON_GetObjectItemCaseSensitive(comp, "role");
        const BubbleRole role = (cJSON_IsString(role_j) && role_j->valuestring &&
                                 std::strcmp(role_j->valuestring, "user") == 0)
                                    ? BubbleRole::kUser
                                    : BubbleRole::kAssistant;
        FlowItem begin;
        begin.kind = FlowKind::BubbleBegin;
        begin.bubble_role = role;
        out.push_back(std::move(begin));
        const cJSON* children = cJSON_GetObjectItemCaseSensitive(comp, "children");
        if (cJSON_IsArray(children)) {
            const cJSON* cid = nullptr;
            cJSON_ArrayForEach(cid, children) {
                if (cJSON_IsString(cid) && cid->valuestring) {
                    WalkToFlow(comps, FindComponentById(comps, cid->valuestring), out, parent_center, role);
                }
            }
        }
        const cJSON* child_one = cJSON_GetObjectItemCaseSensitive(comp, "child");
        if (cJSON_IsString(child_one) && child_one->valuestring) {
            WalkToFlow(comps, FindComponentById(comps, child_one->valuestring), out, parent_center, role);
        }
        FlowItem end;
        end.kind = FlowKind::BubbleEnd;
        end.bubble_role = role;
        out.push_back(std::move(end));
        return;
    }

    if (std::strcmp(type, "Card") == 0) {
        FlowItem begin;
        begin.kind = FlowKind::CardBegin;
        out.push_back(std::move(begin));
        const cJSON* children = cJSON_GetObjectItemCaseSensitive(comp, "children");
        if (cJSON_IsArray(children)) {
            const cJSON* cid = nullptr;
            cJSON_ArrayForEach(cid, children) {
                if (cJSON_IsString(cid) && cid->valuestring) {
                    WalkToFlow(comps, FindComponentById(comps, cid->valuestring), out, parent_center,
                               bubble_role);
                }
            }
        }
        const cJSON* child_one = cJSON_GetObjectItemCaseSensitive(comp, "child");
        if (cJSON_IsString(child_one) && child_one->valuestring) {
            WalkToFlow(comps, FindComponentById(comps, child_one->valuestring), out, parent_center, bubble_role);
        }
        FlowItem end;
        end.kind = FlowKind::CardEnd;
        out.push_back(std::move(end));
        return;
    }

    if (std::strcmp(type, "ResultCard") == 0) {
        item.kind = FlowKind::ResultCard;
        const cJSON* title = cJSON_GetObjectItemCaseSensitive(comp, "title");
        const cJSON* subtitle = cJSON_GetObjectItemCaseSensitive(comp, "subtitle");
        const cJSON* badge = cJSON_GetObjectItemCaseSensitive(comp, "badge");
        const cJSON* icon = cJSON_GetObjectItemCaseSensitive(comp, "icon");
        item.text = cJSON_IsString(title) ? title->valuestring : "";
        item.text2 = cJSON_IsString(subtitle) ? subtitle->valuestring : "";
        item.variant = cJSON_IsString(badge) ? badge->valuestring : "";
        item.done = (cJSON_IsString(icon) && icon->valuestring && std::strcmp(icon->valuestring, "done") == 0) ||
                    cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(comp, "done"));
        out.push_back(std::move(item));
        return;
    }

    if (std::strcmp(type, "Text") == 0) {
        item.kind = FlowKind::Text;
        const cJSON* text = cJSON_GetObjectItemCaseSensitive(comp, "text");
        const cJSON* variant = cJSON_GetObjectItemCaseSensitive(comp, "variant");
        const cJSON* wrap = cJSON_GetObjectItemCaseSensitive(comp, "wrap");
        item.text = cJSON_IsString(text) ? text->valuestring : "";
        item.variant = cJSON_IsString(variant) ? variant->valuestring : "body";
        item.bold = ParseBold(comp) || bubble_role == BubbleRole::kUser;
        item.wrap = !cJSON_IsFalse(wrap);
        out.push_back(std::move(item));
    } else if (std::strcmp(type, "RichText") == 0) {
        item.kind = FlowKind::RichText;
        const cJSON* variant = cJSON_GetObjectItemCaseSensitive(comp, "variant");
        item.variant = cJSON_IsString(variant) ? variant->valuestring : "body";
        const cJSON* arr = cJSON_GetObjectItemCaseSensitive(comp, "spans");
        if (cJSON_IsArray(arr)) {
            const cJSON* sp = nullptr;
            cJSON_ArrayForEach(sp, arr) {
                if (!cJSON_IsObject(sp)) {
                    continue;
                }
                const cJSON* text = cJSON_GetObjectItemCaseSensitive(sp, "text");
                if (!cJSON_IsString(text) || !text->valuestring) {
                    continue;
                }
                SpanRun run;
                run.text = text->valuestring;
                run.bold = ParseBold(sp) || bubble_role == BubbleRole::kUser;
                item.spans.push_back(std::move(run));
            }
        }
        out.push_back(std::move(item));
    } else if (std::strcmp(type, "Header") == 0) {
        item.kind = FlowKind::Header;
        const cJSON* title = cJSON_GetObjectItemCaseSensitive(comp, "title");
        const cJSON* subtitle = cJSON_GetObjectItemCaseSensitive(comp, "subtitle");
        item.text = cJSON_IsString(title) ? title->valuestring : "";
        item.text2 = cJSON_IsString(subtitle) ? subtitle->valuestring : "";
        item.bold = ParseBold(comp);
        out.push_back(std::move(item));
    } else if (std::strcmp(type, "ListItem") == 0) {
        item.kind = FlowKind::ListItem;
        const cJSON* text = cJSON_GetObjectItemCaseSensitive(comp, "text");
        const cJSON* hint = cJSON_GetObjectItemCaseSensitive(comp, "hint");
        item.text = cJSON_IsString(text) ? text->valuestring : "";
        item.text2 = cJSON_IsString(hint) ? hint->valuestring : "";
        item.done = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(comp, "done"));
        item.bold = ParseBold(comp);
        out.push_back(std::move(item));
    } else if (std::strcmp(type, "Badge") == 0) {
        item.kind = FlowKind::Badge;
        const cJSON* text = cJSON_GetObjectItemCaseSensitive(comp, "text");
        item.text = cJSON_IsString(text) ? text->valuestring : "";
        item.bold = ParseBold(comp);
        out.push_back(std::move(item));
    } else if (std::strcmp(type, "Button") == 0) {
        item.kind = FlowKind::Button;
        const cJSON* text = cJSON_GetObjectItemCaseSensitive(comp, "text");
        item.text = cJSON_IsString(text) ? text->valuestring : "OK";
        item.bold = ParseBold(comp);
        const cJSON* action = cJSON_GetObjectItemCaseSensitive(comp, "action");
        const cJSON* aname = action ? cJSON_GetObjectItemCaseSensitive(action, "name") : nullptr;
        if (cJSON_IsString(aname) && aname->valuestring) {
            item.action_name = aname->valuestring;
        }
        out.push_back(std::move(item));
    } else if (std::strcmp(type, "Status") == 0) {
        item.kind = FlowKind::Status;
        const cJSON* label = cJSON_GetObjectItemCaseSensitive(comp, "label");
        const cJSON* value = cJSON_GetObjectItemCaseSensitive(comp, "value");
        item.text = cJSON_IsString(label) ? label->valuestring : "";
        item.text2 = cJSON_IsString(value) ? value->valuestring : "";
        item.bold = ParseBold(comp);
        out.push_back(std::move(item));
    } else if (std::strcmp(type, "Progress") == 0) {
        item.kind = FlowKind::Progress;
        const cJSON* label = cJSON_GetObjectItemCaseSensitive(comp, "label");
        const cJSON* value = cJSON_GetObjectItemCaseSensitive(comp, "value");
        item.text = cJSON_IsString(label) ? label->valuestring : "";
        item.pct = cJSON_IsNumber(value) ? value->valueint : 0;
        out.push_back(std::move(item));
    } else if (std::strcmp(type, "Math") == 0 || std::strcmp(type, "Formula") == 0) {
        item.kind = FlowKind::Math;
        const cJSON* latex = cJSON_GetObjectItemCaseSensitive(comp, "latex");
        if (!cJSON_IsString(latex) || !latex->valuestring) {
            latex = cJSON_GetObjectItemCaseSensitive(comp, "text");
        }
        item.text = cJSON_IsString(latex) ? latex->valuestring : "";
        const cJSON* disp = cJSON_GetObjectItemCaseSensitive(comp, "display");
        item.math_display = cJSON_IsTrue(disp) ||
                            (cJSON_IsString(disp) && disp->valuestring && std::strcmp(disp->valuestring, "true") == 0);
        item.center = parent_center || ParseAlignCenter(comp);
        out.push_back(std::move(item));
    } else if (std::strcmp(type, "Image") == 0) {
        item.kind = FlowKind::Image;
        const cJSON* url = cJSON_GetObjectItemCaseSensitive(comp, "url");
        const cJSON* w = cJSON_GetObjectItemCaseSensitive(comp, "width");
        const cJSON* h = cJSON_GetObjectItemCaseSensitive(comp, "height");
        const cJSON* border = cJSON_GetObjectItemCaseSensitive(comp, "border");
        item.image_url = cJSON_IsString(url) ? url->valuestring : "";
        item.img_w = cJSON_IsNumber(w) ? w->valueint : kDefaultImgW;
        item.img_h = cJSON_IsNumber(h) ? h->valueint : kDefaultImgH;
        item.img_border = !cJSON_IsFalse(border);
        item.center = parent_center || ParseAlignCenter(comp);
        out.push_back(std::move(item));
    } else if (std::strcmp(type, "Divider") == 0) {
        item.kind = FlowKind::Divider;
        out.push_back(std::move(item));
    } else if (std::strcmp(type, "Spacer") == 0) {
        item.kind = FlowKind::Spacer;
        const cJSON* h = cJSON_GetObjectItemCaseSensitive(comp, "height");
        item.spacer_h = cJSON_IsNumber(h) ? h->valueint : kDefaultSpacerH;
        out.push_back(std::move(item));
    } else {
        ESP_LOGW(TAG, "unsupported component skipped");
    }
}

void ConversationPresentation::FlushYunxinSpeech() {
    auto& stream = Assistant_State().stream;
    if (!stream.yunxin_dirty || stream.yunxin_text.empty() || !IsActive()) {
        return;
    }
    FlowItem item;
    item.kind = FlowKind::RichText;
    SpanRun prefix;
    prefix.text = "AI：";
    prefix.bold = true;
    item.spans.push_back(std::move(prefix));
    SpanRun text;
    text.text = stream.yunxin_formatter.Text().c_str();
    item.spans.push_back(std::move(text));
    FlowList chunk;
    chunk.push_back(std::move(item));
    if (!stream.yunxin_rendered || !Assistant_ReplaceYunxinSpeech(std::move(chunk))) {
        Assistant_AppendFlowAndShow(std::move(chunk), false);
    }
    stream.yunxin_rendered = true;
    stream.yunxin_dirty = false;
}

void ConversationPresentation::AddYunxinSpeech(const char* text) {
    if (!ChatCloudIsYunxin() || !IsActive() || text == nullptr || text[0] == '\0') {
        return;
    }
    auto& stream = Assistant_State().stream;
    if (stream.yunxin_text == text) {
        return;
    }
    if (!stream.yunxin_text.empty() && std::strncmp(text, stream.yunxin_text.c_str(), stream.yunxin_text.size()) != 0) {
        FinishYunxinSpeech();
    }
    stream.yunxin_formatter.Append(std::string_view(text).substr(stream.yunxin_text.size()));
    stream.yunxin_text = text;
    stream.yunxin_dirty = true;
}

void ConversationPresentation::FinishYunxinSpeech() {
    auto& stream = Assistant_State().stream;
    if (stream.yunxin_text.empty()) {
        return;
    }
    FlushYunxinSpeech();
    ESP_LOGD(TAG, "speech finalized bytes=%u", static_cast<unsigned>(stream.yunxin_text.size()));
    // Only final text is serialized and saved; intermediate snapshots stay plain text.
    cJSON* root = cJSON_CreateObject();
    auto* body = cJSON_AddObjectToObject(root, "updateComponents");
    cJSON_AddStringToObject(body, "root", "speech");
    auto* comps = cJSON_AddArrayToObject(body, "components");
    auto* comp = cJSON_CreateObject();
    cJSON_AddItemToArray(comps, comp);
    cJSON_AddStringToObject(comp, "id", "speech");
    cJSON_AddStringToObject(comp, "component", "RichText");
    auto* spans = cJSON_AddArrayToObject(comp, "spans");
    auto* prefix = cJSON_CreateObject();
    cJSON_AddItemToArray(spans, prefix);
    cJSON_AddStringToObject(prefix, "text", "AI：");
    cJSON_AddBoolToObject(prefix, "bold", true);
    auto* message = cJSON_CreateObject();
    cJSON_AddItemToArray(spans, message);
    cJSON_AddStringToObject(message, "text", stream.yunxin_formatter.Text().c_str());
    Assistant_PersistTurnJson(root);
    cJSON_Delete(root);
    stream.yunxin_text.clear();
    stream.yunxin_formatter.Reset();
    stream.yunxin_dirty = false;
    stream.yunxin_rendered = false;
}

void ConversationPresentation::AddMessage(const char* role, const char* content) {
    ESP_LOGD(TAG, "AddMessage user=%d assistant=%d bytes=%u", role != nullptr && std::strcmp(role, "user") == 0,
             role != nullptr && std::strcmp(role, "assistant") == 0,
             content != nullptr ? static_cast<unsigned>(std::strlen(content)) : 0);
    if (!IsActive()) {
        return;
    }
    if (content == nullptr || content[0] == '\0') {
        return;
    }

    // Preserve locally generated A2UI (for example camera inserts).
    cJSON* root = cJSON_Parse(content);
    const bool is_a2ui = cJSON_IsObject(root) &&
                         (cJSON_HasObjectItem(root, "updateComponents") || cJSON_HasObjectItem(root, "deleteSurface"));
    if (!is_a2ui) {
        cJSON_Delete(root);
        root = nullptr;
    }
    if (ChatCloudIsYunxin() && (is_a2ui || (role != nullptr && std::strcmp(role, "user") == 0))) {
        FinishYunxinSpeech();
    }
    if (!is_a2ui && ChatCloudIsYunxin() && role != nullptr &&
        (std::strcmp(role, "user") == 0 || std::strcmp(role, "assistant") == 0)) {
        // 网易语音识别与播报文本共用分页和历史保存。
        // Build JSON structurally so quotes, newlines and JSON-looking speech stay text.
        root = cJSON_CreateObject();
        auto* body = cJSON_AddObjectToObject(root, "updateComponents");
        cJSON_AddStringToObject(body, "root", "speech");
        auto* comps = cJSON_AddArrayToObject(body, "components");
        auto* comp = cJSON_CreateObject();
        cJSON_AddItemToArray(comps, comp);
        cJSON_AddStringToObject(comp, "id", "speech");
        cJSON_AddStringToObject(comp, "component", "RichText");
        auto* spans = cJSON_AddArrayToObject(comp, "spans");
        auto* prefix = cJSON_CreateObject();
        cJSON_AddItemToArray(spans, prefix);
        cJSON_AddStringToObject(
            prefix, "text",
            std::strcmp(role, "user") == 0 ? LangString_ASSISTANT_USER_PREFIX : LangString_ASSISTANT_AI_PREFIX);
        cJSON_AddBoolToObject(prefix, "bold", true);
        auto* message = cJSON_CreateObject();
        cJSON_AddItemToArray(spans, message);
        cJSON_AddStringToObject(message, "text", content);
    } else if (!is_a2ui) {
        const char* p = content;
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
            ++p;
        }
        if (*p != '{' && *p != '[') {
            return;
        }
        root = cJSON_Parse(content);
    }
    if (root == nullptr) {
        ESP_LOGW(TAG, "AddMessage: invalid JSON or allocation failed");
        return;
    }

    FlowList chunk;
    bool cleared = false;
    auto feed_one = [&](cJSON* msg) {
        FlowList part;
        const IngestResult r = Assistant_IngestA2uiMessage(msg, part);
        if (r == IngestResult::kClear) {
            assistant_chat_store_wipe();
            cleared = true;
            chunk.clear();
            return;
        }
        if (r == IngestResult::kAppended) {
            Assistant_PersistTurnJson(msg);
            for (auto& it : part) {
                chunk.push_back(std::move(it));
            }
        }
    };

    if (cJSON_IsArray(root)) {
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, root) {
            feed_one(const_cast<cJSON*>(item));
        }
    } else if (cJSON_IsObject(root)) {
        feed_one(root);
    } else {
        ESP_LOGW(TAG, "AddMessage: unexpected JSON type");
    }
    cJSON_Delete(root);

    if (cleared) {
        Display* display = Board::GetInstance().GetDisplay();
        if (display == nullptr) {
            return;
        }
        DisplayLockGuard lock(display);
        if (!lock) {
            return;
        }
        if (!IsActive()) {
            return;
        }
        Assistant_ClearSession();
        Assistant_ShowIdleHint();
        return;
    }
    if (chunk.empty()) {
        return;
    }
    const bool jump_user = role != nullptr && std::strcmp(role, "user") == 0;
    Assistant_QueueOrShowChunk(std::move(chunk), jump_user);
}

// 旧会话/旧网关：把单条「你：…」「AI：…」文本转为气泡并隐藏前缀。
static bool TryConvertLegacyRoleText(FlowList& out, size_t idx) {
    FlowItem& only = out[idx];
    if (only.kind != FlowKind::Text && only.kind != FlowKind::RichText) {
        return false;
    }
    std::string full;
    if (only.kind == FlowKind::RichText) {
        for (const auto& sp : only.spans) {
            full.append(sp.text.data(), sp.text.size());
        }
    } else {
        full.assign(only.text.data(), only.text.size());
    }
    BubbleRole role = BubbleRole::kNone;
    size_t prefix_len = 0;
    static constexpr char kUserPrefix[] = "你：";
    static constexpr char kAiPrefix[] = "AI：";
    static constexpr char kAiPrefixAscii[] = "AI:";
    if (full.rfind(kUserPrefix, 0) == 0) {
        role = BubbleRole::kUser;
        prefix_len = sizeof(kUserPrefix) - 1;
    } else if (full.rfind(kAiPrefix, 0) == 0) {
        role = BubbleRole::kAssistant;
        prefix_len = sizeof(kAiPrefix) - 1;
    } else if (full.rfind(kAiPrefixAscii, 0) == 0) {
        role = BubbleRole::kAssistant;
        prefix_len = sizeof(kAiPrefixAscii) - 1;
    }
    if (role == BubbleRole::kNone) {
        return false;
    }
    std::string body = full.substr(prefix_len);
    const size_t start = body.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) {
        return false;
    }
    body = body.substr(start);

    const SpirString variant = only.variant;
    FlowItem begin;
    begin.kind = FlowKind::BubbleBegin;
    begin.bubble_role = role;
    FlowItem text;
    text.kind = FlowKind::Text;
    text.variant = variant;
    text.text.assign(body.data(), body.size());
    text.bold = role == BubbleRole::kUser;
    FlowItem end;
    end.kind = FlowKind::BubbleEnd;
    end.bubble_role = role;
    only = std::move(begin);
    out.insert(out.begin() + static_cast<std::ptrdiff_t>(idx + 1), std::move(text));
    out.insert(out.begin() + static_cast<std::ptrdiff_t>(idx + 2), std::move(end));
    return true;
}

IngestResult Assistant_IngestA2uiMessage(cJSON* msg, FlowList& out) {
    if (!cJSON_IsObject(msg)) {
        return IngestResult::kNone;
    }
    if (cJSON_GetObjectItemCaseSensitive(msg, "deleteSurface")) {
        return IngestResult::kClear;
    }
    const cJSON* body = cJSON_GetObjectItemCaseSensitive(msg, "updateComponents");
    if (!cJSON_IsObject(body)) {
        return IngestResult::kNone;
    }
    const cJSON* comps = cJSON_GetObjectItemCaseSensitive(body, "components");
    if (!cJSON_IsArray(comps)) {
        return IngestResult::kNone;
    }
    const size_t before = out.size();
    const cJSON* root = cJSON_GetObjectItemCaseSensitive(body, "root");
    if (cJSON_IsString(root) && root->valuestring) {
        WalkToFlow(const_cast<cJSON*>(comps), FindComponentById(const_cast<cJSON*>(comps), root->valuestring), out);
    } else if (cJSON_GetArraySize(comps) > 0) {
        WalkToFlow(const_cast<cJSON*>(comps), cJSON_GetArrayItem(comps, 0), out);
    }
    // 本地照片旧记录使用 Column，新记录使用 Row，统一归入单个图片行块。
    if (out.size() == before + 2 && out[before].kind == FlowKind::RichText && out[before].spans.size() == 1 &&
        out[before].spans[0].bold && out.back().kind == FlowKind::Image &&
        out.back().image_url.find("mem://assistant/upload_") == 0) {
        out.back().text = std::move(out[before].spans[0].text);
        out[before] = std::move(out.back());
        out.pop_back();
    }
    // 兼容旧会话：单条纯文本按 AI 气泡回放；「你：/AI：」前缀文本识别角色并隐藏前缀。
    if (out.size() == before + 1 && !TryConvertLegacyRoleText(out, before) &&
        Assistant_State().layout.replaying_history && out[before].kind == FlowKind::Text) {
        FlowItem text_item = std::move(out[before]);
        FlowItem begin;
        begin.kind = FlowKind::BubbleBegin;
        begin.bubble_role = BubbleRole::kAssistant;
        FlowItem end;
        end.kind = FlowKind::BubbleEnd;
        end.bubble_role = BubbleRole::kAssistant;
        out[before] = std::move(begin);
        out.insert(out.begin() + static_cast<std::ptrdiff_t>(before + 1), std::move(text_item));
        out.insert(out.begin() + static_cast<std::ptrdiff_t>(before + 2), std::move(end));
    }
    return out.size() > before ? IngestResult::kAppended : IngestResult::kNone;
}

void Assistant_PersistTurnJson(cJSON* msg) {
    if (Assistant_State().layout.replaying_history || msg == nullptr) {
        return;
    }
    if (!assistant_chat_store_is_ready()) {
        return;
    }
    char* raw = cJSON_PrintUnformatted(msg);
    if (raw == nullptr) {
        ESP_LOGW(TAG, "persist: PrintUnformatted failed");
        return;
    }
    const esp_err_t err = assistant_chat_store_append(raw, std::strlen(raw));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "persist failed: %s", esp_err_to_name(err));
    }
    cJSON_free(raw);
}

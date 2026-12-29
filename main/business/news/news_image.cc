#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include <esp_heap_caps.h>
#include "news_image.h"
#include "boards/common/board/board.h"
#include "infra/image/image_decode.h"
#include "infra/network/http/api_http.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr int kSlots = 8;
static constexpr int kHttpTimeoutMs = 10000;
static constexpr size_t kMaxBytes = 220 * 1024;

struct ImageSlot {
    lv_obj_t* widget = nullptr;
    uint32_t gen = 0;
    uint8_t* shown = nullptr;  // PSRAM，L8 像素
    lv_image_dsc_t dsc{};
};

struct PendingImage {
    uint32_t gen = 0;
    uint8_t* data = nullptr;
    uint16_t w = 0;
    uint16_t h = 0;
};

static ImageSlot s_slots[kSlots];
static uint32_t s_next_gen = 1;
static std::mutex s_mu;
static std::vector<PendingImage> s_pending;

static void Worker(uint32_t gen, std::string url, int max_w, int max_h) {
    PowerNeedHold hold(PowerNeed::OtaDownload);
    if (!Board::GetInstance().EnsureNetworkReady()) {
        return;
    }
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        return;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        return;
    }
    http->SetTimeout(kHttpTimeoutMs);
    ApiApplyCommonHeaders(http);
    if (!http->Open("GET", url.c_str())) {
        return;
    }
    const int status = http->GetStatusCode();
    std::string data = status == 200 ? http->ReadAll() : std::string();
    http->Close();
    if (status != 200 || data.empty() || data.size() > kMaxBytes) {
        return;
    }
    RasterImage raster;
    if (!DecodeImageToL8(reinterpret_cast<const uint8_t*>(data.data()), data.size(), max_w, max_h, raster) ||
        raster.empty()) {
        return;
    }
    const size_t bytes = static_cast<size_t>(raster.width) * raster.height;
    auto* pixels = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (pixels == nullptr) {
        return;
    }
    std::memcpy(pixels, raster.pixels.data(), bytes);
    std::lock_guard<std::mutex> lock(s_mu);
    s_pending.push_back(PendingImage{gen, pixels, raster.width, raster.height});
}

static void ReleaseSlot(ImageSlot& slot) {
    slot.widget = nullptr;
    slot.gen = 0;
    if (slot.shown != nullptr) {
        heap_caps_free(slot.shown);
        slot.shown = nullptr;
    }
    std::memset(&slot.dsc, 0, sizeof(slot.dsc));
}

void NewsImageLoadAsync(lv_obj_t* image, const char* url, int max_w, int max_h) {
    if (image == nullptr || url == nullptr || url[0] == '\0') {
        return;
    }
    // 同一控件重复调用：作废旧请求
    for (auto& slot : s_slots) {
        if (slot.widget == image) {
            ReleaseSlot(slot);
        }
    }
    ImageSlot* target = nullptr;
    for (auto& slot : s_slots) {
        if (slot.widget == nullptr) {
            target = &slot;
            break;
        }
    }
    if (target == nullptr) {
        return;
    }
    target->widget = image;
    target->gen = s_next_gen++;
    const uint32_t gen = target->gen;
    const std::string copy(url);
    if (!TaskExecutor::Schedule([gen, copy, max_w, max_h] { Worker(gen, copy, max_w, max_h); },
                                TaskDomain::NetworkIo)) {
        ReleaseSlot(*target);
    }
}

void NewsImagePoll() {
    std::vector<PendingImage> ready;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        ready.swap(s_pending);
    }
    for (auto& pending : ready) {
        ImageSlot* target = nullptr;
        for (auto& slot : s_slots) {
            if (slot.gen == pending.gen && slot.widget != nullptr) {
                target = &slot;
                break;
            }
        }
        if (target == nullptr || !lv_obj_is_valid(target->widget)) {
            heap_caps_free(pending.data);
            continue;
        }
        if (target->shown != nullptr) {
            heap_caps_free(target->shown);
        }
        target->shown = pending.data;
        std::memset(&target->dsc, 0, sizeof(target->dsc));
        target->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        target->dsc.header.cf = LV_COLOR_FORMAT_L8;
        target->dsc.header.flags = 0;
        target->dsc.header.w = pending.w;
        target->dsc.header.h = pending.h;
        target->dsc.header.stride = pending.w;
        target->dsc.data_size = static_cast<uint32_t>(pending.w) * pending.h;
        target->dsc.data = pending.data;
        lv_image_set_src(target->widget, &target->dsc);
        lv_obj_invalidate(target->widget);
    }
}

void NewsImageCancelAll() {
    for (auto& slot : s_slots) {
        ReleaseSlot(slot);
    }
    std::lock_guard<std::mutex> lock(s_mu);
    for (auto& pending : s_pending) {
        heap_caps_free(pending.data);
    }
    s_pending.clear();
}

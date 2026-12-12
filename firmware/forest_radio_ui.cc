#include "forest_radio_ui.h"

#include <algorithm>
#include <cstdio>

LV_FONT_DECLARE(font_puhui_20_4);
LV_FONT_DECLARE(font_awesome_20_4);

namespace {
constexpr int Side = 240;
constexpr uint32_t Cream = 0xfff4d6, Mint = 0x54e2b9, Amber = 0xffcb72, PaleBlue = 0xa6d8f4;
extern const uint8_t forest_pixels[] asm("_binary_forest_story_rgb565_start");

const auto Artwork = [] {
    lv_image_dsc_t image{};
    image.header.magic = LV_IMAGE_HEADER_MAGIC;
    image.header.cf = LV_COLOR_FORMAT_RGB565;
    image.header.w = Side;
    image.header.h = Side;
    image.header.stride = Side * 2;
    image.data_size = Side * Side * 2;
    image.data = forest_pixels;
    return image;
}();

void Visible(lv_obj_t* object, bool visible) {
    if (visible == lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN)) {
        if (visible) lv_obj_remove_flag(object, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
    }
}

lv_obj_t* Label(lv_obj_t* parent, int x, int y, int width, const lv_font_t* font,
                uint32_t color, lv_text_align_t align = LV_TEXT_ALIGN_CENTER) {
    auto* label = lv_label_create(parent);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_width(label, width);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(label, align, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
    return label;
}

lv_obj_t* Shape(lv_obj_t* parent, int x, int y, int w, int h, uint32_t color) {
    auto* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_size(box, w, h);
    lv_obj_set_style_bg_color(box, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(box, LV_RADIUS_CIRCLE, 0);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    return box;
}

void SetText(lv_obj_t* label, std::string& cached, const char* text) {
    if (cached == text) return;
    cached = text;
    lv_label_set_text(label, cached.c_str());
}
} // namespace

void ForestRadioUi::Build(lv_obj_t* parent, Display* display) {
    screen_ = lv_obj_create(parent);
    lv_obj_remove_style_all(screen_);
    lv_obj_set_size(screen_, Side, Side);
    lv_obj_remove_flag(screen_, LV_OBJ_FLAG_SCROLLABLE);
    auto* artwork = lv_image_create(screen_);
    lv_image_set_src(artwork, &Artwork);

    auto* wifi = Label(screen_, 9, 5, 28, &font_awesome_20_4, Cream, LV_TEXT_ALIGN_LEFT);
    auto* battery = Label(screen_, 200, 5, 31, &font_awesome_20_4, Cream, LV_TEXT_ALIGN_RIGHT);
    display->MirrorStatusIcons(wifi, battery, true);
    clock_ = Label(screen_, 60, 4, 120, &lv_font_montserrat_20, Cream);
    auto* title = Label(screen_, 10, 149, 220, &lv_font_montserrat_28, Cream);
    lv_label_set_text(title, "Story Quest");

    dot_ = Shape(screen_, 49, 187, 7, 7, Mint);
    status_ = Label(screen_, 58, 179, 124, &font_puhui_20_4, Cream);
    progress_ = Shape(screen_, 60, 207, 120, 3, Amber);
    hint_ = Label(screen_, 8, 217, 224, &font_puhui_20_4, PaleBlue);
    sleep_ = Label(Shape(screen_, 174, 124, 56, 23, 0x09213a),
                   0, 3, 56, &lv_font_montserrat_14, Cream);

    // Independent overlays only invalidate the small areas they cover.
    eyes_[0] = Shape(screen_, 106, 83, 7, 6, 0xf0bf82);
    eyes_[1] = Shape(screen_, 129, 76, 6, 6, 0xf1ba80);
    Shape(eyes_[0], 0, 3, 6, 1, 0x633222);
    Shape(eyes_[1], 0, 3, 5, 1, 0x633222);
    stars_[0] = Shape(screen_, 43, 36, 4, 4, Cream);
    stars_[1] = Shape(screen_, 166, 83, 3, 3, Cream);
    book_light_ = Shape(screen_, 114, 100, 19, 9, 0xffe6a3);
    page_ = Shape(screen_, 127, 100, 3, 8, 0xfff3c5);
    headphone_ = Shape(screen_, 74, 72, 4, 11, Mint);
    Visible(screen_, false);
}

void ForestRadioUi::Show(const char* time, const StoryRadio::Playback& playback, int volume) {
    const auto now = lv_tick_get();
    if (!visible_) {
        volume_ = volume;
        volume_since_ = now - 2000;
        Visible(screen_, true);
        visible_ = true;
    } else if (volume_ != volume) {
        volume_ = volume;
        volume_since_ = now;
    }
    const bool volume_popup = lv_tick_elaps(volume_since_) < 1800;
    const bool playing = playback.state == StoryRadio::State::Playing;
    const bool animating = playing && playback.reserve_ms >= 2500 &&
                           StoryRadio::GetSleepDisplay() == StoryRadio::SleepDisplay::Normal;
    SetText(clock_, last_clock_, time);

    const char* message = "直播中";
    switch (playback.state) {
        case StoryRadio::State::Connecting: message = "正在连接"; break;
        case StoryRadio::State::Buffering: message = "正在缓冲"; break;
        case StoryRadio::State::Reconnecting: message = "正在重连"; break;
        case StoryRadio::State::Playing: break;
    }
    char buffer[24];
    if (volume_popup) {
        snprintf(buffer, sizeof(buffer), "音量 %d%%", volume);
        message = buffer;
    }
    SetText(status_, last_status_, message);
    const bool dot_shown = !volume_popup && (playing || (now / 750) % 2 == 0);
    Visible(dot_, dot_shown);
    lv_obj_set_style_bg_color(dot_, lv_color_hex(playing && playback.reserve_ms >= 2500 ? Mint : Amber), 0);

    const unsigned percent = volume_popup ? unsigned(volume) : playback.progress;
    Visible(progress_, volume_popup || (!playing && percent && percent < 100));
    if (progress_value_ != percent) {
        lv_obj_set_width(progress_, std::max(2u, percent * 120 / 100));
        progress_value_ = percent;
    }
    SetText(hint_, last_hint_, playing ? "长按 BOOT 停止" : "长按 BOOT 取消");
    Visible(lv_obj_get_parent(sleep_), playback.sleep_seconds > 0);
    if (playback.sleep_seconds) {
        snprintf(buffer, sizeof(buffer), "%u:%02u",
                 playback.sleep_seconds / 60, playback.sleep_seconds % 60);
        SetText(sleep_, last_sleep_, buffer);
    }

    const bool eyes_closed = animating && now % 6500 < 350;
    for (auto* eye : eyes_) Visible(eye, eyes_closed);
    Visible(stars_[0], animating && (now / 900) % 3 != 0);
    Visible(stars_[1], animating && (now / 700) % 4 != 0);
    Visible(book_light_, animating);
    if (animating) {
        const auto step = (now / 200) % 20;
        lv_obj_set_style_bg_opa(book_light_, 10 + (step < 10 ? step : 19 - step) * 5, 0);
    }
    const auto page_time = now % 35000;
    Visible(page_, animating && page_time < 800);
    if (animating && page_time < 800) lv_obj_set_x(page_, 126 - int(page_time / 100));
    Visible(headphone_, animating && playback.level > 10);
    if (animating && playback.level > 10)
        lv_obj_set_style_bg_opa(headphone_, std::min(175u, playback.level * 3), 0);
}

void ForestRadioUi::Hide() {
    if (!visible_) return;
    Visible(screen_, false);
    visible_ = false;
}

#include "muse_display.h"

#include <array>
#include <string_view>

#include "application.h"

namespace {
enum class Face { Listening, Thinking, Speaking, Happy, Surprised, Sleepy };

constexpr int FaceSize = 120;
constexpr int FaceTop = 2;
constexpr int SubtitleTop = FaceTop + FaceSize + 6;
constexpr int SubtitleHeight = 76;
constexpr int FaceStride = FaceSize * 4;
constexpr int FaceBytes = FaceStride * FaceSize;
extern const uint8_t muse_pixels[] asm("_binary_muse_faces_bgra_start");

const auto Images = [] {
    std::array<lv_image_dsc_t, 6> images{};
    for (size_t i = 0; i < images.size(); ++i) {
        images[i].header.magic = LV_IMAGE_HEADER_MAGIC;
        images[i].header.cf = LV_COLOR_FORMAT_ARGB8888;
        images[i].header.w = FaceSize;
        images[i].header.h = FaceSize;
        images[i].header.stride = FaceStride;
        images[i].data_size = FaceBytes;
        images[i].data = muse_pixels + i * FaceBytes;
    }
    return images;
}();

Face SelectFace(std::string_view emotion) {
    if (emotion == "thinking" || emotion == "connecting" || emotion == "confused") {
        return Face::Thinking;
    }
    if (emotion == "sleepy" || emotion == "sad" || emotion == "relaxed") {
        return Face::Sleepy;
    }
    if (emotion == "surprised" || emotion == "shocked" || emotion == "embarrassed") {
        return Face::Surprised;
    }
    if (emotion == "happy" || emotion == "laughing" || emotion == "funny" ||
        emotion == "loving" || emotion == "winking" || emotion == "silly" ||
        emotion == "kissy") {
        return Face::Happy;
    }
    if (emotion == "speaking" || Application::GetInstance().GetDeviceState() == kDeviceStateSpeaking) {
        return Face::Speaking;
    }
    return Face::Listening;
}

void ScrollSubtitle(void* object, int32_t offset) {
    lv_obj_scroll_to_y(static_cast<lv_obj_t*>(object), offset, LV_ANIM_OFF);
}
}

void MuseDisplay::SetEmotion(const char* emotion) {
    const auto face = SelectFace(emotion);
    DisplayLockGuard lock(this);
    if (!avatar_) {
        avatar_ = lv_image_create(content_);
        lv_obj_add_flag(avatar_, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_align(avatar_, LV_ALIGN_TOP_MID, 0, FaceTop);

        subtitle_area_ = lv_obj_create(content_);
        lv_obj_remove_style_all(subtitle_area_);
        lv_obj_set_size(subtitle_area_, width_ * 9 / 10, SubtitleHeight);
        lv_obj_add_flag(subtitle_area_, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_add_flag(subtitle_area_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_align(subtitle_area_, LV_ALIGN_TOP_MID, 0, SubtitleTop);
        lv_obj_set_scrollbar_mode(subtitle_area_, LV_SCROLLBAR_MODE_OFF);
    }
    lv_image_set_src(avatar_, &Images[static_cast<size_t>(face)]);
    lv_obj_add_flag(emotion_label_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(avatar_, LV_OBJ_FLAG_HIDDEN);
    showing_avatar_ = true;
    UseSubtitleArea(true);
}

void MuseDisplay::SetIcon(const char* icon) {
    SpiLcdDisplay::SetIcon(icon);
    DisplayLockGuard lock(this);
    if (avatar_) {
        lv_obj_add_flag(avatar_, LV_OBJ_FLAG_HIDDEN);
        UseSubtitleArea(false);
    }
    showing_avatar_ = false;
}

void MuseDisplay::SetPreviewImage(const lv_img_dsc_t* image) {
    SpiLcdDisplay::SetPreviewImage(image);
    DisplayLockGuard lock(this);
    if (!showing_avatar_) {
        return;
    }
    if (image) {
        lv_obj_add_flag(avatar_, LV_OBJ_FLAG_HIDDEN);
        UseSubtitleArea(false);
    } else {
        lv_obj_add_flag(emotion_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(avatar_, LV_OBJ_FLAG_HIDDEN);
        UseSubtitleArea(true);
    }
}

void MuseDisplay::SetChatMessage(const char* role, const char* text) {
    SpiLcdDisplay::SetChatMessage(role, text);
    DisplayLockGuard lock(this);
    UpdateSubtitleScroll();
}

void MuseDisplay::UseSubtitleArea(bool enabled) {
    lv_obj_t* parent = enabled ? subtitle_area_ : content_;
    if (lv_obj_get_parent(chat_message_label_) == parent) {
        return;
    }

    lv_obj_set_parent(chat_message_label_, parent);
    lv_obj_set_pos(chat_message_label_, 0, 0);
    if (enabled) {
        lv_obj_remove_flag(subtitle_area_, LV_OBJ_FLAG_HIDDEN);
        UpdateSubtitleScroll();
    } else {
        lv_anim_delete(subtitle_area_, ScrollSubtitle);
        lv_obj_add_flag(subtitle_area_, LV_OBJ_FLAG_HIDDEN);
    }
}

void MuseDisplay::UpdateSubtitleScroll() {
    if (!subtitle_area_ || lv_obj_get_parent(chat_message_label_) != subtitle_area_) {
        return;
    }
    lv_anim_delete(subtitle_area_, ScrollSubtitle);
    lv_obj_update_layout(subtitle_area_);
    lv_obj_scroll_to_y(subtitle_area_, 0, LV_ANIM_OFF);
    const int32_t overflow = lv_obj_get_height(chat_message_label_) - SubtitleHeight;
    if (overflow <= 0) {
        return;
    }

    lv_anim_t scroll;
    lv_anim_init(&scroll);
    lv_anim_set_var(&scroll, subtitle_area_);
    lv_anim_set_exec_cb(&scroll, ScrollSubtitle);
    lv_anim_set_values(&scroll, 0, overflow);
    lv_anim_set_delay(&scroll, 900);
    lv_anim_set_duration(&scroll, 40 * overflow);
    lv_anim_start(&scroll);
}

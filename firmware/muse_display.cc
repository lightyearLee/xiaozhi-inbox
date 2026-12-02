#include "muse_display.h"

#include <array>
#include <string_view>

#include "application.h"

namespace {
enum class Face { Listening, Thinking, Speaking, Happy, Surprised, Sleepy };

constexpr int FaceSize = 64;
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
}

void MuseDisplay::SetEmotion(const char* emotion) {
    const auto face = SelectFace(emotion);
    DisplayLockGuard lock(this);
    if (!avatar_) {
        avatar_ = lv_image_create(content_);
        lv_obj_move_to_index(avatar_, lv_obj_get_index(emotion_label_));
    }
    lv_image_set_src(avatar_, &Images[static_cast<size_t>(face)]);
    lv_obj_add_flag(emotion_label_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(avatar_, LV_OBJ_FLAG_HIDDEN);
    showing_avatar_ = true;
}

void MuseDisplay::SetIcon(const char* icon) {
    SpiLcdDisplay::SetIcon(icon);
    DisplayLockGuard lock(this);
    if (avatar_) {
        lv_obj_add_flag(avatar_, LV_OBJ_FLAG_HIDDEN);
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
    } else {
        lv_obj_add_flag(emotion_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(avatar_, LV_OBJ_FLAG_HIDDEN);
    }
}

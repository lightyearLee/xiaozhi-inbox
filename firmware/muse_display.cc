#include "muse_display.h"
#include "forest_theme.h"
#include "forest_clock.h"
#include "font_awesome_symbols.h"

#include <array>
#include <string_view>

#include "application.h"

extern const uint8_t muse_pixels[] asm("_binary_muse_faces_bgra_start");

namespace {
enum class Face { Listening, Thinking, Speaking, Happy, Surprised, Sleepy };

constexpr int FaceSize = 120;
constexpr int FaceTop = 2;
constexpr int SubtitleTop = FaceTop + FaceSize + 6;
constexpr int SubtitleHeight = 76;
constexpr int FaceStride = FaceSize * 4;
constexpr int FaceBytes = FaceStride * FaceSize;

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

// Called under the display lock once the clock has allocated its scene.
void MuseDisplay::AttachForest(ForestClock& clock) {
    if (!clock.AttachDialogue(container_)) return;
    for (auto* part : {status_bar_, content_})
        lv_obj_set_style_bg_opa(part, LV_OPA_TRANSP, 0);

    // Keep the horizon visible for short replies. Three rows of text
    // reach the sun and tree line, so fade the sky behind them only.
    shade_ = Forest::Surface(container_, 0, 0, width_, 65, Forest::Night);
    lv_obj_add_flag(shade_, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_add_flag(shade_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(shade_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(shade_, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_move_to_index(shade_, 0);
    lv_obj_set_style_bg_grad_dir(shade_, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_grad_color(shade_, lv_color_hex(0x041427), 0);
    lv_obj_set_style_bg_main_opa(shade_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_grad_opa(shade_, LV_OPA_70, 0);
    lv_obj_set_style_bg_grad_stop(shade_, 175, 0);
}

void MuseDisplay::SetEmotion(const char* emotion) {
    const std::string_view word=emotion ? emotion : "";
    const auto state=Application::GetInstance().GetDeviceState();
    Phase phase=Phase::Hidden;
    if (word=="boot") phase=Phase::Boot;
    else if (state==kDeviceStateConnecting) phase=Phase::Connecting;
    else if (state==kDeviceStateSpeaking) phase=Phase::Speaking;
    else if (state==kDeviceStateListening) {
        if (word=="listening") phase=Phase::Listening;
        else if (word=="thinking" || phase_==Phase::Thinking) phase=Phase::Thinking;
        else phase=Phase::Listening;
    }
    if (phase==Phase::Hidden) {
        // XZ-02 uses bitmap faces and has no emoji font. The upstream emoji
        // renderer would assign nullptr to a label and crash on the next layout.
        SetIcon(word=="neutral" || word.empty() ? FONT_AWESOME_AI_CHIP : FONT_AWESOME_WARNING);
        return;
    }
    const auto face=phase==Phase::Boot ? Face::Happy : SelectFace(word);
    DisplayLockGuard lock(this);
    if (!avatar_) {
        avatar_=lv_image_create(content_);
        lv_obj_add_flag(avatar_,LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_align(avatar_,LV_ALIGN_TOP_MID,0,FaceTop);

        subtitle_area_=lv_obj_create(content_);
        lv_obj_remove_style_all(subtitle_area_);
        lv_obj_set_size(subtitle_area_,width_*9/10,SubtitleHeight);
        lv_obj_add_flag(subtitle_area_,LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_add_flag(subtitle_area_,LV_OBJ_FLAG_HIDDEN);
        lv_obj_align(subtitle_area_,LV_ALIGN_TOP_MID,0,SubtitleTop);
        lv_obj_set_scrollbar_mode(subtitle_area_,LV_SCROLLBAR_MODE_OFF);
        for (size_t i=0;i<bars_.size();++i) {
            const int x=(i<5 ? 13 : width_-48)+(i%5)*7;
            bars_[i]=Forest::Surface(content_,x,92,4,7,Forest::Mint,2);
            lv_obj_add_flag(bars_[i],LV_OBJ_FLAG_IGNORE_LAYOUT);
        }
        pulse_=lv_timer_create([](lv_timer_t* timer) {
            static_cast<MuseDisplay*>(lv_timer_get_user_data(timer))->DrawPulse();
        },240,this);
        lv_timer_pause(pulse_);
    }
    lv_image_set_src(avatar_,&Images[static_cast<size_t>(face)]);
    showing_avatar_=true;
    if (!previewing_) {
        Forest::Visible(emotion_label_,false);
        if (preview_image_) Forest::Visible(preview_image_,false);
        Forest::Visible(avatar_,true);
        UseSubtitleArea(true);
    }
    SetPhase(phase);
}

void MuseDisplay::SetPhase(Phase phase) {
    if (!avatar_) return;
    if (phase_!=phase) beat_=0;
    phase_=phase;
    if (pulse_ && showing_avatar_ && !previewing_ && phase!=Phase::Boot && phase!=Phase::Hidden)
        lv_timer_resume(pulse_);
    else if (pulse_) lv_timer_pause(pulse_);
    DrawPulse();
}

void MuseDisplay::DrawPulse() {
    if (!avatar_) return;
    const bool visible=showing_avatar_ && !previewing_ && phase_!=Phase::Hidden;
    const bool stars=phase_==Phase::Thinking || phase_==Phase::Connecting || phase_==Phase::Boot;
    const auto color=phase_==Phase::Speaking ? Forest::Gold : stars ? Forest::Sky : Forest::Mint;
    for (size_t i=0;i<bars_.size();++i) {
        const auto part=i%5;
        auto* bar=bars_[i];
        Forest::Visible(bar,visible && (!stars || (part>0 && part<4)));
        if (!visible) continue;
        const bool active=stars ? part==1+(beat_%3) : (part+beat_)%5<3;
        const int height=stars ? 4 : active ? 16-2*static_cast<int>(part%3) : 6;
        lv_obj_set_height(bar,height);
        lv_obj_set_y(bar,96-height/2);
        lv_obj_set_style_bg_color(bar,lv_color_hex(color),0);
        lv_obj_set_style_bg_opa(bar,active ? LV_OPA_COVER : LV_OPA_40,0);
    }
    if (phase_!=Phase::Boot) ++beat_;
}

void MuseDisplay::SetIcon(const char* icon) {
    SpiLcdDisplay::SetIcon(icon);
    DisplayLockGuard lock(this);
    if (avatar_) {
        Forest::Visible(avatar_,false);
        UseSubtitleArea(false);
    }
    showing_avatar_=false;
    previewing_=false;
    SetPhase(Phase::Hidden);
}

void MuseDisplay::SetPreviewImage(const lv_img_dsc_t* image) {
    SpiLcdDisplay::SetPreviewImage(image);
    DisplayLockGuard lock(this);
    previewing_=image!=nullptr;
    if (showing_avatar_) {
        if (!previewing_) Forest::Visible(emotion_label_,false);
        Forest::Visible(avatar_,!previewing_);
        UseSubtitleArea(!previewing_);
    }
    SetPhase(phase_);
}

void MuseDisplay::SetChatMessage(const char* role, const char* text) {
    SpiLcdDisplay::SetChatMessage(role,text);
    DisplayLockGuard lock(this);
    const std::string_view incoming=text ? text : "";
    const std::string_view speaker=role ? role : "";
    const bool continuation=last_role_==speaker && !last_subtitle_.empty() &&
        incoming.substr(0,last_subtitle_.size())==last_subtitle_;
    if (incoming!=last_subtitle_ || speaker!=last_role_) UpdateSubtitleScroll(continuation);
    last_role_=speaker;
    last_subtitle_=incoming;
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
        if (shade_) Forest::Visible(shade_, false);
        lv_anim_delete(subtitle_area_, ScrollSubtitle);
        lv_obj_add_flag(subtitle_area_, LV_OBJ_FLAG_HIDDEN);
    }
}

void MuseDisplay::UpdateSubtitleScroll(bool preserve) {
    if (!subtitle_area_ || lv_obj_get_parent(chat_message_label_) != subtitle_area_) {
        return;
    }
    const int32_t previous=preserve ? lv_obj_get_scroll_y(subtitle_area_) : 0;
    lv_anim_delete(subtitle_area_,ScrollSubtitle);
    lv_obj_update_layout(subtitle_area_);
    lv_obj_scroll_to_y(subtitle_area_,previous,LV_ANIM_OFF);
    if (shade_) Forest::Visible(shade_, lv_obj_get_height(chat_message_label_) > 52);
    const int32_t overflow = lv_obj_get_height(chat_message_label_) - SubtitleHeight;
    if (overflow <= previous) {
        return;
    }

    lv_anim_t scroll;
    lv_anim_init(&scroll);
    lv_anim_set_var(&scroll, subtitle_area_);
    lv_anim_set_exec_cb(&scroll, ScrollSubtitle);
    lv_anim_set_values(&scroll, previous, overflow);
    lv_anim_set_delay(&scroll, 900);
    lv_anim_set_duration(&scroll, 40 * (overflow-previous));
    lv_anim_start(&scroll);
}

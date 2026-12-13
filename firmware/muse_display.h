#pragma once

#include "display/lcd_display.h"
#include <array>
#include <string>

class ForestClock;
class MuseDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;

    void AttachForest(ForestClock& clock);
    void SetEmotion(const char* emotion) override;
    void SetIcon(const char* icon) override;
    void SetPreviewImage(const lv_img_dsc_t* image) override;
    void SetChatMessage(const char* role, const char* text) override;

private:
    void UseSubtitleArea(bool enabled);
    void UpdateSubtitleScroll(bool preserve=false);
    enum class Phase { Hidden, Boot, Connecting, Listening, Thinking, Speaking };
    void SetPhase(Phase phase);
    void DrawPulse();
    std::array<lv_obj_t*,10> bars_{};
    lv_timer_t* pulse_=nullptr;
    Phase phase_=Phase::Hidden;
    unsigned beat_=0;
    bool previewing_=false;
    std::string last_role_, last_subtitle_;
    lv_obj_t* shade_ = nullptr;
    lv_obj_t* avatar_ = nullptr;
    lv_obj_t* subtitle_area_ = nullptr;
    bool showing_avatar_ = false;
};

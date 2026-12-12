#pragma once

#include <array>
#include <string>

#include "display/display.h"
#include "story_radio.h"

class ForestRadioUi {
public:
    void Build(lv_obj_t* parent, Display* display);
    void Show(const char* time, const StoryRadio::Playback& playback, int volume);
    void Hide();

private:
    lv_obj_t* screen_ = nullptr;
    lv_obj_t* clock_ = nullptr;
    lv_obj_t* dot_ = nullptr;
    lv_obj_t* status_ = nullptr;
    lv_obj_t* progress_ = nullptr;
    lv_obj_t* sleep_ = nullptr;
    lv_obj_t* hint_ = nullptr;
    lv_obj_t* book_light_ = nullptr;
    lv_obj_t* page_ = nullptr;
    lv_obj_t* headphone_ = nullptr;
    std::array<lv_obj_t*, 2> eyes_{}, stars_{};
    bool visible_ = false;
    int volume_ = -1;
    uint32_t volume_since_ = 0;
    unsigned progress_value_ = 0;
    std::string last_clock_, last_status_, last_hint_, last_sleep_;
};

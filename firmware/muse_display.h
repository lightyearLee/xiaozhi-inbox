#pragma once

#include "display/lcd_display.h"

class MuseDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;

    void SetEmotion(const char* emotion) override;
    void SetIcon(const char* icon) override;
    void SetPreviewImage(const lv_img_dsc_t* image) override;

private:
    lv_obj_t* avatar_ = nullptr;
    bool showing_avatar_ = false;
};

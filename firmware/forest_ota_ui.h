#pragma once
#include "desktop_ota.h"
#include "lvgl.h"

class ForestOtaUi {
public:
    void Build(lv_obj_t* parent);
    void Show(const DesktopOta::Status& status);
    void Hide();

private:
    lv_obj_t *root_ = nullptr, *line_ = nullptr, *phase_ = nullptr, *value_ = nullptr;
    lv_obj_t *bar_ = nullptr, *origin_ = nullptr, *hint_ = nullptr;
};

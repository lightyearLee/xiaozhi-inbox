#pragma once
#include "lvgl.h"

class SystemOverlay {
public:
    enum class Kind { Connected, Volume, Rotation, Standby, LowBattery, Failure };
    static void Post(Kind kind, int value=0, const char* text=nullptr);
    void Build(lv_obj_t* parent);
    void Show(bool allowed, const char* network_error, bool offline);
private:
    lv_obj_t *root_=nullptr, *label_, *bar_, *offline_;
};

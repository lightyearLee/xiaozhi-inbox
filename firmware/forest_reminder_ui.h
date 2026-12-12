#pragma once
#include "lvgl.h"
#include <string>

std::string CountdownText(unsigned seconds, bool compact=false);

class ForestReminderUi {
public:
    void Build(lv_obj_t* parent);
    void Timer(unsigned remaining, unsigned total);
    void Ring(bool alarm, const char* time, bool save_failed=false);
    void Hide();

private:
    lv_obj_t *root_=nullptr, *title_, *arc_, *clock_, *days_, *badge_, *foot_;
    unsigned last_remaining_=~0u, last_total_=~0u;
};

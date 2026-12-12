#pragma once
#include "inbox_model.h"
#include "lvgl.h"
#include <array>

class ForestInboxUi {
public:
    void Build(lv_obj_t* parent);
    void Hide();
    void List(const std::vector<DeskMessage>& messages, size_t selected, const char* status);
    void Read(const DeskMessage& message, bool alert, size_t position, size_t count, const DeskMessage* next,
              bool saving, const char* error);

private:
    lv_obj_t *root_=nullptr, *head_, *envelope_, *title_, *body_, *next_, *hint_, *page_number_;
    std::array<lv_obj_t*,3> cards_{}, rows_{};
    std::vector<std::string> pages_;
    DeskMessage previous_;
    uint32_t shown_ms_=0, last_tick_=0;
    unsigned layout_=0;
    void Choose(unsigned layout);
    void Paginate(const DeskMessage& message, bool alert, bool multiple);
};

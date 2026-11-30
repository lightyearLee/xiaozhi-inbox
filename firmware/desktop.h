#pragma once
#include "display/display.h"
#include <array>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>
enum class DeskKey { Boot, Prev, Next, Calendar, List };
struct DeskMessage { std::string id, title, text; };
class Desktop {
public:
    void Start(Display* display);
    bool Press(DeskKey key);
private:
    enum class Page { Home, Month, List, Detail };
    Display* display_ = nullptr;
    lv_obj_t* panel_ = nullptr;
    lv_obj_t* header_ = nullptr;
    lv_obj_t* title_ = nullptr;
    lv_obj_t* body_ = nullptr;
    lv_obj_t* hint_ = nullptr;
    lv_obj_t* clock_ = nullptr;
    lv_obj_t* calendar_ = nullptr;
    std::array<lv_obj_t*,42> dates_{};
    int calendar_day_ = -1;
    void UpdateCalendar(const tm& date);
    std::mutex mutex_;
    Page page_ = Page::Home;
    uint32_t page_tick_ = 0;
    std::vector<DeskMessage> snapshot_, pending_;
    std::vector<std::string> acknowledged_;
    std::string selection_, weather_ = "天气更新中", weather_range_, last_render_;
    bool have_snapshot_ = false, storage_ = false;
    void Tick();
    void Poll();
    bool Merge(const std::string& json);
    void Restore();
    void Save();
    size_t Selected() const;
};

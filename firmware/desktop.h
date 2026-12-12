#pragma once
#include "display/display.h"
#include "forest_radio_ui.h"
#include <array>
#include <functional>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>
enum class DeskKey { Boot, BootLong, Prev, Next, Calendar, List };
struct DeskMessage { std::string id, title, text; };
class Desktop {
public:
    void Start(Display* display, std::function<void()> wake_display, std::function<bool(bool)> update_standby);
    bool Press(DeskKey key);
private:
    enum class Page { Home, Month, Update, List, Detail };
    Display* display_ = nullptr;
    lv_obj_t* panel_ = nullptr;
    lv_obj_t* header_ = nullptr;
    lv_obj_t* title_ = nullptr;
    lv_obj_t* body_ = nullptr;
    lv_obj_t* hint_ = nullptr;
    lv_obj_t* face_ = nullptr;
    lv_obj_t *lunar_label_, *date_label_, *time_label_, *weather_label_, *range_label_;
    lv_obj_t* battery_percent_ = nullptr;
    int32_t date_width_with_percent_ = 0;
    int clock_date_key_ = -2;
    int clock_battery_level_ = -2;
    bool clock_battery_fits_ = false;
    lv_obj_t *air_label_, *wind_label_, *weather_time_label_;
    lv_obj_t *tomorrow_weather_label_, *tomorrow_range_label_;
    ForestRadioUi forest_radio_;
    void BuildClock();
    void UpdateClockHeader(const tm& date, bool synced);
    void UpdateClock(const tm& date, bool synced, const char* time);
    lv_obj_t* calendar_ = nullptr;
    std::array<lv_obj_t*,42> dates_{};
    int calendar_day_ = -1;
    void UpdateCalendar(const tm& date);
    std::mutex mutex_;
    Page page_ = Page::Home;
    uint32_t page_tick_ = 0;
    std::vector<DeskMessage> snapshot_, pending_;
    std::vector<std::string> acknowledged_;
    std::string selection_, weather_ = "等待天气", weather_range_ = "--", last_render_;
    std::string wind_ = "--", air_quality_ = "--", weather_time_, weather_day_;
    std::string tomorrow_day_, tomorrow_weather_, tomorrow_range_;
    bool have_snapshot_ = false, storage_ = false;
    std::function<void()> wake_display_;
    std::function<bool(bool)> update_standby_;
    std::array<int64_t,2> deadlines_{};
    std::array<bool,2> ringing_{};
    int64_t timer_due_us_ = 0, next_tone_us_ = 0;
    bool inbox_chime_ = false, tone_scheduled_ = false;
    void RegisterReminders();
    void StoreDeadline(size_t slot, int64_t due);
    void CheckReminders();
    void Tick();
    void Poll();
    bool RefreshWeather();
    bool RefreshAir();
    bool Merge(const std::string& json);
    void Restore();
    void Save();
    size_t Selected() const;
};

#pragma once
#include "display/display.h"
#include "forest_radio_ui.h"
#include "forest_clock.h"
#include "forest_ota_ui.h"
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
    lv_obj_t* network_notice_ = nullptr;
    ForestClock forest_clock_;
    ForestOtaUi ota_ui_;
    ForestRadioUi forest_radio_;
    DeskForecast forecast_;
    std::mutex mutex_;
    Page page_ = Page::Home;
    uint32_t page_tick_ = 0;
    std::vector<DeskMessage> snapshot_, pending_;
    std::vector<std::string> acknowledged_;
    std::string selection_, last_render_;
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

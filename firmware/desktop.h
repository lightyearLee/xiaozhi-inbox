#pragma once
#include "display/display.h"
#include "forest_radio_ui.h"
#include "forest_clock.h"
#include "forest_ota_ui.h"
#include "forest_inbox_ui.h"
#include "forest_reminder_ui.h"
#include "system_overlay.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <array>
#include <functional>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>
enum class DeskKey { Boot, BootLong, Prev, Next, Calendar, List };
class MuseDisplay;
class Desktop {
public:
    void Start(MuseDisplay* display, std::function<void()> wake_display, std::function<bool(bool)> update_standby);
    bool Press(DeskKey key);
private:
    enum class Page { Home, Month, Update, List, Detail };
    Display* display_ = nullptr;
    lv_obj_t* panel_ = nullptr;
    SystemOverlay overlay_;
    bool seen_wifi_=false, was_connected_=false, low_battery_=false;
    uint32_t wifi_changed_=0;
    ForestClock forest_clock_;
    ForestOtaUi ota_ui_;
    ForestRadioUi forest_radio_;
    DeskForecast forecast_;
    std::mutex mutex_;
    Page page_ = Page::Home;
    uint32_t page_tick_ = 0;
    DeskInbox::State inbox_;
    ForestInboxUi inbox_ui_;
    std::mutex inbox_write_;
    TaskHandle_t inbox_task_ = nullptr;
    std::string confirm_id_;
    uint32_t last_confirm_ = 0;
    bool ack_failed_ = false, retrigger_poll_ = false;
    const char* inbox_status_ = "等待同步";
    std::string selection_;
    bool have_snapshot_ = false, storage_ = false;
    std::function<void()> wake_display_;
    std::function<bool(bool)> update_standby_;
    std::array<int64_t,2> deadlines_{};
    std::array<bool,2> ringing_{};
    int64_t timer_due_us_ = 0, next_tone_us_ = 0;
    unsigned timer_total_ = 0;
    uint32_t timer_view_until_ = 0;
    bool show_timer_ = false, stop_requested_ = false;
    bool reminder_save_failed_ = false;
    ForestReminderUi reminder_ui_;
    unsigned TimerRemaining() const;
    void StopReminder();
    bool inbox_chime_ = false, tone_scheduled_ = false;
    void RegisterReminders();
    void StoreDeadline(size_t slot, int64_t due, unsigned duration=0);
    void CheckReminders();
    void Tick();
    void Poll();
    bool RefreshWeather();
    bool RefreshAir();
    bool Merge(const std::string& json);
    void Restore();
    bool SaveInbox(const DeskInbox::State& state);
    void ConfirmInbox();
    size_t Selected() const;
};

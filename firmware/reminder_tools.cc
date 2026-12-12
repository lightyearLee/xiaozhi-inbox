#include "desktop.h"
#include "application.h"
#include "assets/lang_config.h"
#include "mcp_server.h"
#include <esp_log.h>
#include <esp_timer.h>
#include <nvs.h>
#include <algorithm>

namespace {
constexpr time_t ClockReady = 1735689600; // 2025-01-01 UTC
constexpr const char* Keys[] = {"alarm", "timer"};
struct TimerMeta {
    int64_t due;
    uint32_t version;
    uint32_t duration;
};

time_t nextAlarm(time_t now, int hour, int minute, int days) {
    tm date{};
    localtime_r(&now, &date);
    date.tm_hour = hour;
    date.tm_min = minute;
    date.tm_sec = 0;
    date.tm_mday += days;
    time_t due = mktime(&date);
    if (days == 0 && due <= now) {
        ++date.tm_mday;
        due = mktime(&date);
    }
    return due;
}
}

void Desktop::RegisterReminders() {
    nvs_handle_t handle;
    if (nvs_open_from_partition("deskstore", "reminders", NVS_READONLY, &handle) == ESP_OK) {
        for (size_t i = 0; i < deadlines_.size(); ++i)
            nvs_get_i64(handle, Keys[i], &deadlines_[i]);
        TimerMeta meta{};
        size_t size=sizeof(meta);
        if (nvs_get_blob(handle,"timer_meta",&meta,&size)==ESP_OK && size==sizeof(meta) &&
            meta.version==1 && meta.due==deadlines_[1] && meta.duration>=1 && meta.duration<=604800)
            timer_total_=meta.duration;
        nvs_close(handle);
    }
    auto& mcp = McpServer::GetInstance();
    mcp.AddTool("self.clock.set_alarm",
        "设置本机一次性北京时间闹钟。hour 为24小时制，minute 为分钟。days_from_today 为今天起的天数，0 表示下一次该时刻，1 表示明天。同类新设置替换旧设置。请调用成功后再确认。",
        PropertyList({Property("hour", kPropertyTypeInteger, 0, 23),
                      Property("minute", kPropertyTypeInteger, 0, 59),
                      Property("days_from_today", kPropertyTypeInteger, 0, 0, 365)}),
        [this](const PropertyList& p) -> ReturnValue {
            time_t now = time(nullptr);
            if (now < ClockReady) throw std::runtime_error("设备正在校时，请稍后再设闹钟");
            time_t due = nextAlarm(now, p["hour"].value<int>(), p["minute"].value<int>(),
                                   p["days_from_today"].value<int>());
            std::lock_guard<std::mutex> lock(mutex_);
            StoreDeadline(0, due);
            tm local{};
            localtime_r(&due, &local);
            char stamp[32];
            strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M", &local);
            return std::string("已设置北京时间闹钟 ") + stamp;
        });
    mcp.AddTool("self.clock.start_countdown",
        "启动本机倒计时，到期响铃。把用户说的时长换算成秒。替换当前倒计时，请调用成功后再确认。",
        PropertyList({Property("seconds", kPropertyTypeInteger, 1, 604800)}),
        [this](const PropertyList& p) -> ReturnValue {
            int seconds = p["seconds"].value<int>();
            std::lock_guard<std::mutex> lock(mutex_);
            time_t now = time(nullptr);
            if (now < ClockReady) throw std::runtime_error("设备正在校时，请稍后重试");
            StoreDeadline(1,now+seconds,seconds);
            show_timer_=true;
            return std::string("已启动倒计时，秒数 ") + std::to_string(seconds);
        });
    mcp.AddTool("self.clock.cancel",
        "取消或停止本机闹钟或倒计时。kind 填 alarm 或 timer。",
        PropertyList({Property("kind", kPropertyTypeString)}),
        [this](const PropertyList& p) -> ReturnValue {
            auto kind = p["kind"].value<std::string>();
            if (kind != "alarm" && kind != "timer") throw std::runtime_error("请选择 alarm 或 timer");
            std::lock_guard<std::mutex> lock(mutex_);
            StoreDeadline(kind == "alarm" ? 0 : 1, 0);
            return true;
        });
}

unsigned Desktop::TimerRemaining() const {
    if (!timer_due_us_ || !deadlines_[1]) return 0;
    const auto left=timer_due_us_-esp_timer_get_time();
    return left>0 ? static_cast<unsigned>((left+999999)/1000000) : 0;
}

// Existing alarm and timer keys remain the authoritative deadlines.
void Desktop::StoreDeadline(size_t slot,int64_t due,unsigned duration) {
    nvs_handle_t handle;
    auto err=nvs_open_from_partition("deskstore","reminders",NVS_READWRITE,&handle);
    if (err!=ESP_OK) throw std::runtime_error("提醒保存失败");
    if (slot==1) {
        err=nvs_erase_key(handle,"timer_meta");
        if (err==ESP_ERR_NVS_NOT_FOUND) err=ESP_OK;
        if (err==ESP_OK) err=nvs_commit(handle);
    }
    if (err==ESP_OK) err=nvs_set_i64(handle,Keys[slot],due);
    if (err==ESP_OK) err=nvs_commit(handle);
    if (err==ESP_OK && slot==1) {
        timer_total_=0;
        if (due && duration) {
            const TimerMeta meta{due,1,duration};
            if (nvs_set_blob(handle,"timer_meta",&meta,sizeof(meta))==ESP_OK && nvs_commit(handle)==ESP_OK)
                timer_total_=duration;
        }
        timer_due_us_=due && duration ? esp_timer_get_time()+int64_t(duration)*1000000 : 0;
        timer_view_until_=0;
        show_timer_=false;
    }
    nvs_close(handle);
    if (err!=ESP_OK) throw std::runtime_error("提醒保存失败");
    deadlines_[slot]=due;
    ringing_[slot]=false;
    reminder_save_failed_=false;
    ESP_LOGI("Reminders","%s %s",Keys[slot],due ? "armed" : "cleared");
}

void Desktop::StopReminder() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stop_requested_ && (ringing_[0] || ringing_[1])) {
        try {
            StoreDeadline(ringing_[0] ? 0 : 1,0);
        } catch (const std::exception& e) {
            reminder_save_failed_=true;
            ESP_LOGE("Reminders","%s",e.what());
        }
    }
    stop_requested_=false;
}

void Desktop::CheckReminders() {
    auto& app = Application::GetInstance();
    const auto state = app.GetDeviceState();
    const int64_t mono = esp_timer_get_time();
    const time_t now = time(nullptr);
    if (deadlines_[1] && !timer_due_us_ && now>=ClockReady && deadlines_[1]>now) {
        const auto seconds=std::min<int64_t>(deadlines_[1]-now,604800);
        timer_due_us_=mono+seconds*1000000;
    }
    for (size_t i = 0; i < deadlines_.size(); ++i) {
        if (deadlines_[i] <= 0 || ringing_[i]) continue;
        bool due = i == 1 && timer_due_us_ ? mono >= timer_due_us_ :
                   now >= ClockReady && now >= deadlines_[i];
        if (due) {
            ringing_[i] = true;
            next_tone_us_ = 0;
            ESP_LOGI("Reminders", "%s due", Keys[i]);
        }
    }
    bool ring = ringing_[0] || ringing_[1];
    if (stop_requested_ || tone_scheduled_ || (state != kDeviceStateIdle && state != kDeviceStateListening)) return;
    if (ring ? mono < next_tone_us_ : (!inbox_chime_ || state != kDeviceStateIdle)) return;
    tone_scheduled_ = true;
    app.Schedule([this]() {
        auto& app = Application::GetInstance();
        bool alarm;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            tone_scheduled_ = false;
            if (stop_requested_) return;
            alarm = ringing_[0] || ringing_[1];
            auto state = app.GetDeviceState();
            if (state != kDeviceStateIdle && !(alarm && state == kDeviceStateListening)) return;
            if (!alarm && !inbox_chime_) return;
            if (alarm) next_tone_us_ = esp_timer_get_time() + 5000000;
            else inbox_chime_ = false;
        }
        wake_display_();
        app.PlayReminderSound(alarm ? Lang::Sounds::P3_DESK_ALARM : Lang::Sounds::P3_DESK_MESSAGE,
                              alarm ? 72 : 52);
        ESP_LOGI("Reminders", "%s tone queued", alarm ? "clock" : "inbox");
    });
}

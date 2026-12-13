#include "desktop.h"
#include "muse_display.h"
#include "network_notice.h"
#include <wifi_station.h>
#include "desktop_ota.h"
#include "story_radio.h"
#include "radio_policy.h"
#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <memory>
#include <cstring>
#include <cstdlib>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_wifi.h>
#include <esp_log.h>
#include <nvs_flash.h>
#include <cJSON.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

LV_FONT_DECLARE(font_puhui_20_4);
namespace {
constexpr int InboxIntervalSeconds = 5 * 60;
constexpr int WeatherIntervalSeconds = 60 * 60;
constexpr char feed_url[] = "https://api.github.com/repos/lightyearLee/xiaozhi-inbox/contents/xiaozhi/message.json?ref=main";
constexpr char radio_url[] = "https://api.github.com/repos/lightyearLee/xiaozhi-inbox/contents/xiaozhi/radio.json?ref=main";
constexpr char sky_url[] = "https://api.open-meteo.com/v1/forecast?latitude=39.92&longitude=116.44"
    "&current=temperature_2m,weather_code,wind_speed_10m,wind_direction_10m"
    "&daily=weather_code,temperature_2m_min,temperature_2m_max&wind_speed_unit=ms&timezone=Asia%2FShanghai&forecast_days=2";
constexpr char air_url[] = "https://air-quality-api.open-meteo.com/v1/air-quality?latitude=39.92&longitude=116.44"
    "&current=us_aqi&timezone=Asia%2FShanghai&forecast_days=1";

using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
Json parse(const std::string& s) { return Json(cJSON_ParseWithOpts(s.c_str(), nullptr, true), cJSON_Delete); }
const cJSON* field(const cJSON* obj,const char* key) { return cJSON_GetObjectItemCaseSensitive(obj,key); }
std::string stringValue(const cJSON* v) { return cJSON_IsString(v) ? v->valuestring : ""; }
bool unpack(const cJSON* array, std::vector<DeskMessage>& out) {
    if (!cJSON_IsArray(array)) return false;
    const cJSON* item;
    cJSON_ArrayForEach(item,array) {
        const auto* id=field(item,"id");
        const auto* title=field(item,"title");
        const auto* text=field(item,"text");
        if (!cJSON_IsString(id) || !cJSON_IsString(text) || (title && !cJSON_IsString(title))) return false;
        DeskMessage m{id->valuestring,stringValue(title),text->valuestring};
        if (m.id.empty() || m.id.size()>128 || m.text.empty() || m.text.size()>640 ||
            m.title.size()>80 || DeskInbox::Contains(out,m.id) ||
            !DeskInbox::ValidUtf8(m.id) || !DeskInbox::ValidUtf8(m.title) || !DeskInbox::ValidUtf8(m.text))
            return false;
        if (m.title.empty()) m.title="消息提醒";
        out.push_back(std::move(m));
    }
    return true;
}

bool pack(cJSON* obj,const char* name,const std::vector<DeskMessage>& messages) {
    auto* array=cJSON_AddArrayToObject(obj,name);
    if (!array) return false;
    for (const auto& m : messages) {
        auto* row=cJSON_CreateObject();
        if (!row) return false;
        if (!cJSON_AddItemToArray(array,row)) {
            cJSON_Delete(row);
            return false;
        }
        if (!cJSON_AddStringToObject(row,"id",m.id.c_str()) ||
            !cJSON_AddStringToObject(row,"title",m.title.c_str()) ||
            !cJSON_AddStringToObject(row,"text",m.text.c_str())) return false;
    }
    return true;
}

bool ValidFeedText(const std::string& raw) {
    if (raw.size()>65536 || !DeskInbox::ValidUtf8(raw)) return false;
    // cJSON represents strings as C strings. Reject encoded NUL before parsing.
    for (size_t i=0; i+1<raw.size(); ++i) {
        if (raw[i]!='\\') continue;
        if (raw.compare(i,6,"\\u0000")==0) return false;
        ++i;
    }
    return true;
}

bool get(const char* url, const char* service, std::string& out) {
    const DesktopOta::BackgroundNetwork use;
    if (!use) return false;
    esp_http_client_config_t cfg{};
    cfg.url=url; cfg.timeout_ms=15000; cfg.crt_bundle_attach=esp_crt_bundle_attach;
    cfg.user_agent="CoolKitDesktop/1.7.4 (github.com/lightyearLee/xiaozhi-inbox)"; cfg.buffer_size=2048;
    cfg.event_handler=[](esp_http_client_event_t* e) -> esp_err_t {
        if (DesktopOta::Installing()) return ESP_FAIL;
        if (e->event_id==HTTP_EVENT_ON_DATA) {
            auto& body=*static_cast<std::string*>(e->user_data);
            if (body.size()<=65536) body.append(static_cast<const char*>(e->data),e->data_len);
        }
        return ESP_OK;
    };
    cfg.user_data=&out;
    auto h=esp_http_client_init(&cfg);
    if (!h) return false;
    esp_http_client_set_header(h,"Accept-Encoding","identity");
    if(url == feed_url || url == radio_url) esp_http_client_set_header(h,"Accept","application/vnd.github.raw+json");
    const auto err=esp_http_client_perform(h);
    const int status=esp_http_client_get_status_code(h);
    esp_http_client_cleanup(h);
    if (err!=ESP_OK || status!=200 || out.size()>65536) {
        ESP_LOGW("Desktop","%s fetch failed: %s HTTP %d",service,esp_err_to_name(err),status);
        return false;
    }
    return true;
}
const char* sky(int c) {
    if(c==0)return "晴";
    if(c<=2)return "少云";
    if(c==3)return "阴";
    if(c==45||c==48)return "雾";
    if(c>=95)return "雷雨";
    if((c>=71&&c<=77)||c==85||c==86)return "雪";
    return "雨";
}
}

bool Desktop::SaveInbox(const DeskInbox::State& state) {
    if (!storage_) return false;
    Json json(cJSON_CreateObject(),cJSON_Delete);
    if (!json || !pack(json.get(),"current",state.current) || !pack(json.get(),"pending",state.pending)) return false;
    auto* array=cJSON_AddArrayToObject(json.get(),"seen");
    if (!array) return false;
    for (const auto& id : state.seen) {
        auto* value=cJSON_CreateString(id.c_str());
        if (!value) return false;
        if (!cJSON_AddItemToArray(array,value)) {
            cJSON_Delete(value);
            return false;
        }
    }
    std::unique_ptr<char,decltype(&cJSON_free)> data(cJSON_PrintUnformatted(json.get()),cJSON_free);
    if (!data) return false;
    const auto size=strlen(data.get())+1;
    // Keep room for the previous copy and NVS garbage collection in the 3 MiB partition.
    if (size>=1024*1024) return false;
    nvs_handle_t handle;
    auto err=nvs_open_from_partition("deskstore","inbox",NVS_READWRITE,&handle);
    if (err==ESP_OK) {
        err=nvs_set_blob(handle,"state",data.get(),size);
        if(err==ESP_OK)err=nvs_commit(handle);
        nvs_close(handle);
    }
    if(err!=ESP_OK) ESP_LOGW("Desktop","Inbox persistence: %s",esp_err_to_name(err));
    return err==ESP_OK;
}

void Desktop::Restore() {
    storage_=nvs_flash_init_partition("deskstore")==ESP_OK;
    nvs_handle_t handle;
    if (!storage_ || nvs_open_from_partition("deskstore","inbox",NVS_READONLY,&handle)!=ESP_OK) return;
    size_t size=0;
    std::string raw;
    if (nvs_get_blob(handle,"state",nullptr,&size)==ESP_OK && size && size<1024*1024) {
        raw.resize(size);
        if (nvs_get_blob(handle,"state",raw.data(),&size)!=ESP_OK) raw.clear();
    }
    nvs_close(handle);
    auto json=parse(raw);
    DeskInbox::State restored;
    if (!json || !unpack(field(json.get(),"current"),restored.current) ||
        !unpack(field(json.get(),"pending"),restored.pending)) return;
    const cJSON* id;
    cJSON_ArrayForEach(id,field(json.get(),"seen"))
        if (cJSON_IsString(id)) restored.seen.emplace_back(id->valuestring);
    if (restored.seen.size()>DeskInbox::MaxSeen)
        restored.seen.erase(restored.seen.begin(),restored.seen.end()-DeskInbox::MaxSeen);
    inbox_=std::move(restored);
    have_snapshot_=true;
    inbox_status_=nullptr;
}

void Desktop::ConfirmInbox() {
    std::lock_guard<std::mutex> serial(inbox_write_);
    DeskInbox::State next;
    std::string id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (confirm_id_.empty()) return;
        id=confirm_id_;
        next=inbox_;
    }
    const bool saved=DeskInbox::Confirm(next,id) && SaveInbox(next);
    std::lock_guard<std::mutex> lock(mutex_);
    if (saved) {
        inbox_=std::move(next);
        if (inbox_.pending.empty()) inbox_chime_=false;
        if (inbox_status_ && !strcmp(inbox_status_,"待确认已满")) retrigger_poll_=true;
    }
    ack_failed_=!saved;
    confirm_id_.clear();
    last_confirm_=lv_tick_get();
}

bool Desktop::Merge(const std::string& raw) {
    auto json=ValidFeedText(raw) ? parse(raw) : Json(nullptr,cJSON_Delete);
    const auto* version=field(json.get(),"version");
    const auto* messages=field(json.get(),"messages");
    std::vector<DeskMessage> incoming;
    if (!cJSON_IsNumber(version) || version->valuedouble!=1 || cJSON_GetArraySize(messages)>20 ||
        !unpack(messages,incoming)) return false;
    std::lock_guard<std::mutex> serial(inbox_write_);
    DeskInbox::State next;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (have_snapshot_ && incoming==inbox_.current) {
            inbox_status_=nullptr;
            return true;
        }
        next=inbox_;
    }
    size_t added=0;
    if (!DeskInbox::Merge(next,std::move(incoming),added)) {
        std::lock_guard<std::mutex> lock(mutex_);
        inbox_status_="待确认已满";
        return true;
    }
    if (!SaveInbox(next)) {
        std::lock_guard<std::mutex> lock(mutex_);
        inbox_status_="保存失败";
        return true;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    inbox_=std::move(next);
    have_snapshot_=true;
    inbox_status_=nullptr;
    if (added) {
        inbox_chime_=true;
        if (page_!=Page::Update) page_=Page::Home;
        page_tick_=lv_tick_get();
        ESP_LOGI("Reminders","inbox received %u new",unsigned(added));
    }
    if (!DeskInbox::Contains(inbox_.current,selection_)) {
        selection_=inbox_.current.empty() ? "" : inbox_.current.front().id;
        if (page_==Page::Detail) page_=Page::List;
    }
    return true;
}
namespace {
std::string windText(double speed, const cJSON* direction) {
    constexpr std::array<double, 12> bounds{0.3,1.6,3.4,5.5,8.0,10.8,13.9,17.2,20.8,24.5,28.5,32.7};
    const int force = std::upper_bound(bounds.begin(), bounds.end(), speed) - bounds.begin();
    std::string from;
    if (force && cJSON_IsNumber(direction) && direction->valuedouble >= 0 && direction->valuedouble <= 360) {
        constexpr const char* names[]{"北","东北","东","东南","南","西南","西","西北"};
        from = names[static_cast<int>((direction->valuedouble + 22.5) / 45) % 8];
        from += "风";
    }
    return from + std::to_string(force) + "级";
}

std::string forecastTime(time_t value, bool utc, const char* format) {
    tm parts{};
    char text[32]{};
    if (utc) gmtime_r(&value, &parts);
    else localtime_r(&value, &parts);
    strftime(text, sizeof(text), format, &parts);
    return text;
}

time_t nextMidnight(tm local) {
    ++local.tm_mday;
    local.tm_hour = local.tm_min = local.tm_sec = 0;
    return mktime(&local);
}

bool validTemperature(const cJSON* item) {
    return cJSON_IsNumber(item) && item->valuedouble >= -100 && item->valuedouble <= 70;
}

std::string temperatureRange(double low, double high) {
    return std::to_string(lround(low)) + " ~ " + std::to_string(lround(high)) + "°C";
}

struct ForecastDay {
    std::string date, condition, range;
    int code = -1;
};

struct WeatherReading {
    std::string temperature, stamp, range, wind;
    int code = -1;
    ForecastDay tomorrow;
};

bool readOpenMeteo(const std::string& raw, time_t now, const std::string& today,
                   const std::string& tomorrow, WeatherReading& w) {
    auto j = parse(raw);
    const auto* current = field(j.get(), "current");
    const auto* temp = field(current, "temperature_2m");
    const auto* code = field(current, "weather_code");
    const auto stamp = stringValue(field(current, "time")).substr(0, 16);
    if (!validTemperature(temp) || !cJSON_IsNumber(code) || stamp.size() != 16 || stamp.substr(0,10) != today) return false;
    if (stamp < forecastTime(now - 2*3600, false, "%Y-%m-%dT%H:%M") ||
        stamp > forecastTime(now + 30*60, false, "%Y-%m-%dT%H:%M")) {
        ESP_LOGW("Desktop", "Discarding stale forecast timestamp %.16s", stamp.c_str());
        return false;
    }
    w.code = code->valueint;
    w.temperature = std::to_string(lround(temp->valuedouble)) + "°";
    w.stamp = stamp;
    const auto* daily = field(j.get(), "daily");
    const auto* dates = field(daily, "time");
    for (int i = 0; i < cJSON_GetArraySize(dates); ++i) {
        const auto day = stringValue(cJSON_GetArrayItem(dates, i));
        if (day != today && day != tomorrow) continue;
        const auto* low = cJSON_GetArrayItem(field(daily, "temperature_2m_min"), i);
        const auto* high = cJSON_GetArrayItem(field(daily, "temperature_2m_max"), i);
        if (!validTemperature(low) || !validTemperature(high) || low->valuedouble > high->valuedouble) continue;
        auto range = temperatureRange(low->valuedouble, high->valuedouble);
        if (day == today) {
            w.range = std::move(range);
        } else {
            const auto* condition = cJSON_GetArrayItem(field(daily, "weather_code"), i);
            if (cJSON_IsNumber(condition) && condition->valueint >= 0 && condition->valueint <= 99)
                w.tomorrow = {day, sky(condition->valueint), std::move(range), condition->valueint};
        }
    }
    const auto* speed = field(current, "wind_speed_10m");
    if (cJSON_IsNumber(speed) && speed->valuedouble >= 0)
        w.wind = windText(speed->valuedouble, field(current, "wind_direction_10m"));
    return true;
}

int metSky(const cJSON* data) {
    const auto code = stringValue(field(field(field(data, "next_1_hours"), "summary"), "symbol_code"));
    if (code.empty()) return -1;
    if (code.find("thunder") != std::string::npos) return 95;
    if (code.find("snow") != std::string::npos || code.find("sleet") != std::string::npos) return 71;
    if (code.find("rain") != std::string::npos) return 61;
    if (code == "fog") return 45;
    if (code == "cloudy") return 3;
    return code.find("clearsky") == 0 ? 0 : 2;
}

void readMetNorway(const std::string& raw, time_t now, time_t midnight, const std::string& tomorrow,
                   WeatherReading& w) {
    // Parse one hourly entry at a time so the full multi-day JSON tree never occupies the heap.
    const auto key = raw.find("\"timeseries\"");
    const auto start = key == std::string::npos ? key : raw.find('[', key);
    if (start == std::string::npos) return;

    constexpr auto utcFormat = "%Y-%m-%dT%H:00:00Z";
    const auto hour = forecastTime(now, true, utcFormat);
    const auto first = forecastTime(midnight, true, utcFormat);
    const auto noon = forecastTime(midnight + 12*3600, true, utcFormat);
    const auto after = forecastTime(midnight + 24*3600, true, utcFormat);
    const char* cursor = raw.c_str() + start + 1;
    double low = 70, high = -100;
    int samples = 0, tomorrow_code = -1;
    std::string last_hour;
    for (int i = 0; i < 72; ++i) {
        const char* end = nullptr;
        Json entry(cJSON_ParseWithOpts(cursor, &end, false), cJSON_Delete);
        if (!entry || !end || end <= cursor) break;
        const auto stamp = stringValue(field(entry.get(), "time"));
        if (stamp >= after) break;
        const auto* data = field(entry.get(), "data");
        const auto* details = field(field(data, "instant"), "details");
        const auto* temp = field(details, "air_temperature");
        if (validTemperature(temp)) {
            if (stamp == hour) {
                const auto code = metSky(data);
                w.code = code;
                w.temperature = std::to_string(lround(temp->valuedouble)) + "°";
                w.stamp = forecastTime(now, false, "%Y-%m-%dT%H:00");
                const auto* speed = field(details, "wind_speed");
                if (cJSON_IsNumber(speed) && speed->valuedouble >= 0)
                    w.wind = windText(speed->valuedouble, field(details, "wind_from_direction"));
            } else if (stamp >= first && stamp > last_hour) {
                last_hour = stamp;
                low = std::min(low, temp->valuedouble);
                high = std::max(high, temp->valuedouble);
                ++samples;
                const auto code = metSky(data);
                // Mention precipitation or fog if expected. Otherwise use local midday.
                if (code >= 0 && (tomorrow_code < 0 || (code >= 45 && code > tomorrow_code) ||
                                  (stamp == noon && tomorrow_code < 45)))
                    tomorrow_code = code;
            }
        }
        while (*end && static_cast<unsigned char>(*end) <= 32) ++end;
        if (*end != ',') break;
        cursor = end + 1;
    }
    if (samples == 24 && tomorrow_code >= 0)
        w.tomorrow = {tomorrow, sky(tomorrow_code), temperatureRange(low, high), tomorrow_code};
}
}

bool Desktop::RefreshWeather() {
    const time_t now = time(nullptr);
    if (now < 1735689600) return false;
    tm local{};
    localtime_r(&now, &local);
    const time_t midnight = nextMidnight(local);
    const auto today = forecastTime(now, false, "%Y-%m-%d");
    const auto tomorrow = forecastTime(midnight, false, "%Y-%m-%d");
    std::string raw;
    WeatherReading w;
    const bool primary = get(sky_url, "Weather", raw) && readOpenMeteo(raw, now, today, tomorrow, w);
    if (!primary || w.tomorrow.date.empty()) {
        raw.clear();
        if (get("https://api.met.no/weatherapi/locationforecast/2.0/compact?lat=39.92&lon=116.44", "MET Norway", raw)) {
            WeatherReading fallback;
            readMetNorway(raw, now, midnight, tomorrow, fallback);
            if (!primary) w = std::move(fallback);
            else w.tomorrow = std::move(fallback.tomorrow);
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (!w.stamp.empty()) {
        auto& current = forecast_;
        if (!w.range.empty() || current.day != today) current.range = std::move(w.range);
        current.day = today;
        current.temperature = std::move(w.temperature);
        current.code = w.code;
        current.observation = w.stamp.substr(11, 5);
        current.wind = std::move(w.wind);
        current.updated = now;
        ESP_LOGI("Desktop", "Weather updated via %s: %s %s",
                 primary ? "Open-Meteo" : "MET Norway", w.stamp.c_str(), current.temperature.c_str());
    }
    const bool next_ready = w.tomorrow.date == tomorrow;
    if (next_ready) {
        forecast_.next_day = std::move(w.tomorrow.date);
        forecast_.next_sky = std::move(w.tomorrow.condition);
        forecast_.next_code = w.tomorrow.code;
        forecast_.next_range = std::move(w.tomorrow.range);
        forecast_.next_updated = now;
    }
    return !w.stamp.empty() && next_ready;
}

bool Desktop::RefreshAir() {
    std::string raw;
    if (!get(air_url,"Air quality",raw)) return false;
    auto j = parse(raw);
    auto aqi = field(field(j.get(),"current"),"us_aqi");
    if (!cJSON_IsNumber(aqi) || aqi->valuedouble < 0 || aqi->valuedouble >= 1000) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    forecast_.aqi = lround(aqi->valuedouble);
    forecast_.air_updated = time(nullptr);
    return true;
}
void Desktop::Poll() {
    int64_t next_inbox = 0, next_weather = 0, next_air = 0, next_radio = 0;
    int last_local_day = -1;
    const auto can_poll = []() {
        return WifiStation::GetInstance().IsConnected() &&
               !DesktopOta::Installing() &&
               Application::GetInstance().GetDeviceState() == kDeviceStateIdle;
    };
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        if (!can_poll()) continue;

        int64_t now = esp_timer_get_time() / 1000000;
        const bool streaming = StoryRadio::Enabled();
        const auto enough_reserve = []() { const auto playback=StoryRadio::GetPlayback();
            return playback.state==StoryRadio::State::Playing &&
                playback.reserve_ms>=RadioPolicy::BackgroundMs; };
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (retrigger_poll_) {
                next_inbox=now;
                retrigger_poll_=false;
            }
        }
        if (now >= next_inbox && (!streaming || enough_reserve())) {
            next_inbox = now + InboxIntervalSeconds;
            std::string raw;
            if ((!get(feed_url,"Inbox",raw) || !Merge(raw)) && !DesktopOta::Installing()) {
                std::lock_guard<std::mutex> lock(mutex_);
                inbox_status_=have_snapshot_ ? "上次结果" : "同步失败";
            }
            continue;  // Space the next HTTPS request by at least one poll tick.
        }
        now = esp_timer_get_time() / 1000000;
        const time_t wall_time = time(nullptr);
        tm local{};
        localtime_r(&wall_time, &local);
        const int local_day = local.tm_year * 366 + local.tm_yday;
        if (last_local_day != local_day) {
            last_local_day = local_day;
            next_weather = now;
        }
        if (now >= next_weather && (!streaming || enough_reserve()) && can_poll()) {
            next_weather = now + (RefreshWeather() ? WeatherIntervalSeconds : 300);
            continue;  // Space the next HTTPS request by at least one poll tick.
        }
        now = esp_timer_get_time() / 1000000;
        if (!streaming && now >= next_radio && can_poll()) {
            next_radio = now + 3600;
            std::string raw;
            if (get(radio_url, "Story Quest live station", raw)) {
                auto config = parse(raw);
                const auto* station = field(config.get(), "station");
                if (cJSON_GetNumberValue(field(config.get(), "version")) == 1 &&
                    stringValue(field(station, "id")) == "story-quest") {
                    StoryRadio::UpdateLiveSources(stringValue(field(station, "live_aac")),
                                                  stringValue(field(station, "url")));
                }
            }
            continue;
        }
        if (now >= next_air && (!streaming || enough_reserve()) && can_poll()) {
            next_air = now + (RefreshAir() ? WeatherIntervalSeconds : 300);
        }
    }
}
size_t Desktop::Selected() const{
    for(size_t i=0;i<inbox_.current.size();++i)if(inbox_.current[i].id==selection_)return i;
    return 0;
}
bool Desktop::Press(DeskKey key){
    std::lock_guard<std::mutex> lock(mutex_);
    if (key == DeskKey::Boot && (ringing_[0] || ringing_[1])) {
        if (!stop_requested_) {
            stop_requested_=true;
            Application::GetInstance().Schedule([this]() { StopReminder(); });
        }
        return true;
    }
    if (DesktopOta::Installing()) return true;
    if (key==DeskKey::Boot && (!confirm_id_.empty() ||
        (last_confirm_ && lv_tick_elaps(last_confirm_)<350))) return true;
    if (Application::GetInstance().GetDeviceState()!=kDeviceStateIdle) return false;
    if (key==DeskKey::Calendar || key==DeskKey::List || key==DeskKey::Boot) {
        show_timer_=false;
        timer_view_until_=0;
    }
    if (page_ == Page::Update) {
        if (key == DeskKey::Calendar || key == DeskKey::List) {
            page_ = Page::Home;
        } else if (key == DeskKey::Boot) {
            if (DesktopOta::GetStatus().ready) DesktopOta::Install();
            else DesktopOta::Check();
        }
        return true;
    }
    if (page_ == Page::Month && key == DeskKey::BootLong) {
        page_ = Page::Update;
        DesktopOta::Check();
        return true;
    }
    bool list=page_==Page::List||page_==Page::Detail;
    if(key==DeskKey::Calendar)page_=page_==Page::Month?Page::Home:Page::Month;
    else if(key==DeskKey::List)page_=list?Page::Home:Page::List;
    else if(key==DeskKey::Boot && list){
        page_=page_==Page::Detail?Page::List:inbox_.current.empty()?Page::Home:Page::Detail;
    }else if(key==DeskKey::Boot && page_==Page::Home && !inbox_.pending.empty()){
        if (inbox_task_) {
            confirm_id_=inbox_.pending.front().id;
            ack_failed_=false;
            xTaskNotifyGive(inbox_task_);
        } else ack_failed_=true;
    }else if(list && (key==DeskKey::Prev||key==DeskKey::Next)){
        if(!inbox_.current.empty()){
            const size_t n=inbox_.current.size(),offset=key==DeskKey::Next?1:n-1;
            selection_=inbox_.current[(Selected()+offset)%n].id;
        }
    }else return false;
    page_tick_=lv_tick_get();return true;
}
void Desktop::Start(MuseDisplay* display, std::function<void()> wake_display, std::function<bool(bool)> update_standby){
    wake_display_ = std::move(wake_display);
    update_standby_ = std::move(update_standby);
    display_=display;Restore();setenv("TZ","CST-8",1);tzset();
    RegisterReminders();
    StoryRadio::Register();
    {
        DisplayLockGuard guard(display_);
        panel_=lv_obj_create(lv_screen_active());lv_obj_remove_style_all(panel_);
        lv_obj_set_size(panel_,240,240);lv_obj_set_style_bg_color(panel_,lv_color_hex(0x102825),0);
        lv_obj_set_style_bg_opa(panel_,LV_OPA_COVER,0);lv_obj_remove_flag(panel_,LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(panel_,LV_OBJ_FLAG_HIDDEN);
        forest_clock_.Build(panel_);
        display->AttachForest(forest_clock_);
        display_->MirrorStatusIcons(forest_clock_.WifiIcon(), nullptr);
        forest_radio_.Build(panel_, display_);
        ota_ui_.Build(panel_);
        inbox_ui_.Build(panel_);
        reminder_ui_.Build(panel_);
        overlay_.Build(panel_);
        lv_timer_create([](lv_timer_t* t){static_cast<Desktop*>(lv_timer_get_user_data(t))->Tick();},200,this);
    }
    xTaskCreate([](void* arg) {
        auto* owner=static_cast<Desktop*>(arg);
        for (;;) {
            ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
            owner->ConfirmInbox();
        }
    },"inbox-write",6144,this,2,&inbox_task_);
    xTaskCreate([](void* arg){static_cast<Desktop*>(arg)->Poll();},"desk-net",8192,this,2,nullptr);
}
void Desktop::Tick(){
    std::unique_lock<std::mutex> lock(mutex_,std::try_to_lock);
    if(!lock.owns_lock())return;
    auto& app=Application::GetInstance();
    if (DesktopOta::BootCheckDue(lv_tick_get(),app.GetDeviceState()==kDeviceStateIdle))
        app.Schedule([] { DesktopOta::ConfirmBoot(); });
    CheckReminders();
    const bool ringing = ringing_[0] || ringing_[1];
    StoryRadio::SetAlarm(ringing);
    if (!update_standby_(ringing || !inbox_.pending.empty() || page_ == Page::Update)) {
        forest_radio_.Hide();
        inbox_ui_.Hide();
        reminder_ui_.Hide();
        return;
    }
    if (!ringing && !DesktopOta::Installing() &&
        Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
        forest_radio_.Hide();
        inbox_ui_.Hide();
        reminder_ui_.Hide();
        timer_view_until_=0;
        forest_clock_.Dialogue(time(nullptr));
        lv_obj_add_flag(panel_, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    const uint32_t elapsed=lv_tick_elaps(page_tick_);
    if(page_==Page::Month && elapsed>=20000)page_=Page::Home;
    time_t now=time(nullptr);tm local{};localtime_r(&now,&local);bool synced=local.tm_year>=125;
    char hm[8]="--:--";if(synced)strftime(hm,sizeof(hm),"%H:%M",&local);
    bool alert=page_==Page::Home && !inbox_.pending.empty();
    bool month=!ringing && page_==Page::Month;
    const bool home = !ringing && page_ == Page::Home && !alert && !StoryRadio::Enabled();
    lv_obj_remove_flag(panel_,LV_OBJ_FLAG_HIDDEN);
    const bool connected=WifiStation::GetInstance().IsConnected();
    if (!connected && was_connected_) wifi_changed_=lv_tick_get();
    if (connected && !was_connected_ && seen_wifi_ && lv_tick_elaps(wifi_changed_)>1200)
        SystemOverlay::Post(SystemOverlay::Kind::Connected);
    if (connected) seen_wifi_=true;
    was_connected_=connected;
    overlay_.Show(home,DeskNetworkNotice::Current(),!connected);
    if (ringing) {
        ota_ui_.Hide();
        inbox_ui_.Hide();
        forest_clock_.Hide();
        forest_radio_.Hide();
        reminder_ui_.Ring(ringing_[0],hm,reminder_save_failed_);
        return;
    }
    const auto remaining=TimerRemaining();
    const auto tick=lv_tick_get();
    if (show_timer_ && page_==Page::Home && remaining && !alert && !DesktopOta::Installing()) {
        timer_view_until_=tick+8000;
        show_timer_=false;
    }
    if (remaining && page_==Page::Home && !alert && !DesktopOta::Installing() &&
        timer_view_until_ && static_cast<int32_t>(timer_view_until_-tick)>0) {
        ota_ui_.Hide();
        inbox_ui_.Hide();
        forest_clock_.Hide();
        forest_radio_.Hide();
        overlay_.Show(false,nullptr,false);
        reminder_ui_.Timer(remaining,timer_total_);
        return;
    }
    reminder_ui_.Hide();
    if (page_ == Page::Update || DesktopOta::Installing()) {
        inbox_ui_.Hide();
        forest_clock_.Hide();
        forest_radio_.Hide();
        ota_ui_.Show(DesktopOta::GetStatus());
        return;
    }
    ota_ui_.Hide();
    if (!ringing && (alert || page_==Page::List || page_==Page::Detail)) {
        forest_clock_.Hide();
        forest_radio_.Hide();
        if (alert) {
            const auto& queue=inbox_.pending;
            inbox_ui_.Read(queue.front(),true,0,queue.size(),queue.size()>1 ? &queue[1] : nullptr,
                           !confirm_id_.empty(),ack_failed_ ? "保存失败，按键重试" : nullptr);
        } else if (page_==Page::Detail && !inbox_.current.empty()) {
            const auto selected=Selected();
            inbox_ui_.Read(inbox_.current[selected],false,selected,inbox_.current.size(),nullptr,false,nullptr);
        } else inbox_ui_.List(inbox_.current,Selected(),inbox_status_);
        return;
    }
    inbox_ui_.Hide();
    if (month || home) {
        forest_radio_.Hide();
        int level = -1;
        bool charging = false, discharging = false;
        if (!Board::GetInstance().GetBatteryLevel(level,charging,discharging)) level = -1;
        if (level>=0 && !charging && level<=15 && !low_battery_) {
            low_battery_=true;
            SystemOverlay::Post(SystemOverlay::Kind::LowBattery);
        } else if (charging || level>=20) low_battery_=false;
        std::string reminder;
        if (!month && (static_cast<unsigned>(time(nullptr))/5)%2) {
            if (remaining) reminder="> "+CountdownText(remaining,true);
            else if (deadlines_[0]>now && synced) {
                tm alarm{};
                const time_t due=deadlines_[0];
                localtime_r(&due,&alarm);
                char value[12];
                strftime(value,sizeof(value),"A %H:%M",&alarm);
                reminder=value;
            }
        }
        forest_clock_.Show(local,synced,now,forecast_,month,level,charging,reminder);
        return;
    }
    forest_clock_.Hide();
    forest_radio_.Show(hm,StoryRadio::GetPlayback(),
                       Board::GetInstance().GetAudioCodec()->output_volume());
}

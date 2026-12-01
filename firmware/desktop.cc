#include "desktop.h"
#include "application.h"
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
constexpr char sky_url[] = "https://api.open-meteo.com/v1/forecast?latitude=39.92&longitude=116.44"
    "&current=temperature_2m,weather_code,wind_speed_10m,wind_direction_10m"
    "&daily=temperature_2m_min,temperature_2m_max&wind_speed_unit=ms&timezone=Asia%2FShanghai&forecast_days=1";
constexpr char air_url[] = "https://air-quality-api.open-meteo.com/v1/air-quality?latitude=39.92&longitude=116.44"
    "&current=us_aqi&timezone=Asia%2FShanghai&forecast_days=1";

using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
Json parse(const std::string& s) { return Json(cJSON_ParseWithOpts(s.c_str(), nullptr, true), cJSON_Delete); }
const cJSON* field(const cJSON* obj,const char* key) { return cJSON_GetObjectItemCaseSensitive(obj,key); }
std::string stringValue(const cJSON* v) { return cJSON_IsString(v) ? v->valuestring : ""; }
bool contains(const std::vector<DeskMessage>& v,const std::string& id) {
    return std::any_of(v.begin(),v.end(),[&](const DeskMessage& m){return m.id==id;});
}
bool unpack(const cJSON* array, std::vector<DeskMessage>& out) {
    if (!cJSON_IsArray(array)) return false;
    const cJSON* item;
    cJSON_ArrayForEach(item,array) {
        DeskMessage m{stringValue(field(item,"id")),stringValue(field(item,"title")),stringValue(field(item,"text"))};
        if (m.id.empty() || m.id.size()>128 || m.text.empty() || m.text.size()>640 ||
            m.title.size()>80 || contains(out,m.id)) return false;
        if (m.title.empty()) m.title="消息提醒";
        out.push_back(std::move(m));
    }
    return true;
}
void pack(cJSON* obj,const char* name,const std::vector<DeskMessage>& v) {
    auto a=cJSON_AddArrayToObject(obj,name);
    for (const auto& m:v) {
        auto row=cJSON_CreateObject(); cJSON_AddItemToArray(a,row);
        cJSON_AddStringToObject(row,"id",m.id.c_str()); cJSON_AddStringToObject(row,"title",m.title.c_str());
        cJSON_AddStringToObject(row,"text",m.text.c_str());
    }
}
bool get(const char* url, const char* service, std::string& out) {
    esp_http_client_config_t cfg{};
    cfg.url=url; cfg.timeout_ms=8000; cfg.crt_bundle_attach=esp_crt_bundle_attach;
    cfg.user_agent="CoolKit-Desktop/1"; cfg.buffer_size=2048;
    cfg.event_handler=[](esp_http_client_event_t* e) -> esp_err_t {
        if (e->event_id==HTTP_EVENT_ON_DATA) {
            auto& body=*static_cast<std::string*>(e->user_data);
            if (body.size()<=65536) body.append(static_cast<const char*>(e->data),e->data_len);
        }
        return ESP_OK;
    };
    cfg.user_data=&out;
    auto h=esp_http_client_init(&cfg);
    if (!h) return false;
    if(url == feed_url) esp_http_client_set_header(h,"Accept","application/vnd.github.raw+json");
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
std::vector<std::string> wrap(const std::string& s,size_t cols) {
    std::vector<std::string> lines(1);
    size_t count=0;
    for(size_t i=0;i<s.size();) {
        unsigned char ch=s[i];
        size_t bytes=ch<128?1:ch<224?2:ch<240?3:4;
        if(ch=='\n'){lines.emplace_back();count=0;++i;continue;}
        if(count==cols){lines.emplace_back();count=0;}
        lines.back().append(s,i,bytes);i+=bytes;++count;
    }
    return lines;
}
lv_obj_t* label(lv_obj_t* parent,int x,int y,int w,int h,int color,const lv_font_t* font) {
    auto l=lv_label_create(parent);lv_obj_set_pos(l,x,y);lv_obj_set_size(l,w,h);
    lv_obj_set_style_text_font(l,font,0);lv_obj_set_style_text_color(l,lv_color_hex(color),0);
    lv_label_set_long_mode(l,LV_LABEL_LONG_CLIP);lv_label_set_text(l,"");return l;
}
}
void Desktop::Save() {
    if(!storage_)return;
    Json j(cJSON_CreateObject(),cJSON_Delete);pack(j.get(),"current",snapshot_);pack(j.get(),"pending",pending_);
    auto a=cJSON_AddArrayToObject(j.get(),"seen");
    for(const auto& id:acknowledged_)cJSON_AddItemToArray(a,cJSON_CreateString(id.c_str()));
    std::unique_ptr<char,decltype(&cJSON_free)> data(cJSON_PrintUnformatted(j.get()),cJSON_free);
    nvs_handle_t h;
    if(data && nvs_open_from_partition("deskstore","inbox",NVS_READWRITE,&h)==ESP_OK){
        auto err=nvs_set_blob(h,"state",data.get(),strlen(data.get())+1);
        if(err==ESP_OK)err=nvs_commit(h);
        nvs_close(h);
        if(err!=ESP_OK)ESP_LOGW("Desktop","Inbox persistence: %s",esp_err_to_name(err));
    }
}
void Desktop::Restore(){
    storage_=nvs_flash_init_partition("deskstore")==ESP_OK;
    nvs_handle_t h;
    if(!storage_||nvs_open_from_partition("deskstore","inbox",NVS_READONLY,&h)!=ESP_OK)return;
    size_t size=0;std::string raw;
    if(nvs_get_blob(h,"state",nullptr,&size)==ESP_OK && size && size<1024*1024){
        raw.resize(size);
        if(nvs_get_blob(h,"state",raw.data(),&size)!=ESP_OK)raw.clear();
    }
    nvs_close(h);auto j=parse(raw);
    if(!j)return;
    std::vector<DeskMessage> current,queued;
    if(!unpack(field(j.get(),"current"),current)||!unpack(field(j.get(),"pending"),queued))return;
    snapshot_.swap(current);pending_.swap(queued);have_snapshot_=true;
    const cJSON* id;
    cJSON_ArrayForEach(id,field(j.get(),"seen"))if(cJSON_IsString(id))acknowledged_.emplace_back(id->valuestring);
}
bool Desktop::Merge(const std::string& raw){
    auto j=parse(raw);if(!j)return false;
    auto ver=field(j.get(),"version");auto arr=field(j.get(),"messages");
    std::vector<DeskMessage> incoming;
    if(!cJSON_IsNumber(ver)||ver->valuedouble!=1||cJSON_GetArraySize(arr)>20||!unpack(arr,incoming))return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto equal=[](const DeskMessage& a,const DeskMessage& b){return a.id==b.id && a.text==b.text && a.title==b.title;};
    if(have_snapshot_ && std::equal(incoming.begin(),incoming.end(),snapshot_.begin(),snapshot_.end(),equal))return true;
    const size_t previous_pending = pending_.size();
    for(const auto& m:incoming){
        auto q=std::find_if(pending_.begin(),pending_.end(),[&](const DeskMessage& x){return x.id==m.id;});
        if(q!=pending_.end())*q=m;
        else if(!contains(snapshot_,m.id) && std::find(acknowledged_.begin(),acknowledged_.end(),m.id)==acknowledged_.end())pending_.push_back(m);
    }
    if (pending_.size() > previous_pending) {
        inbox_chime_ = true;
        page_ = Page::Home;
        page_tick_ = lv_tick_get();
        ESP_LOGI("Reminders", "inbox received %u new", unsigned(pending_.size() - previous_pending));
    }
    snapshot_.swap(incoming);have_snapshot_=true;
    if(!contains(snapshot_,selection_)){
        selection_=snapshot_.empty()?"":snapshot_.front().id;
        if(page_==Page::Detail)page_=Page::List;
    }
    Save();return true;
}
void Desktop::RefreshWeather() {
    std::string weather = "天气暂无";
    std::string weather_time;
    std::string range = "--";
    std::string wind = "--";
    std::string air = "--";
    char text[64];

    std::string raw;
    if (get(sky_url, "Weather", raw)) {
        auto json = parse(raw);
        const auto current = field(json.get(), "current");
        const auto daily = field(json.get(), "daily");
        const auto temperature = field(current, "temperature_2m");
        const auto code = field(current, "weather_code");
        const auto low = cJSON_GetArrayItem(field(daily, "temperature_2m_min"), 0);
        const auto high = cJSON_GetArrayItem(field(daily, "temperature_2m_max"), 0);
        if (cJSON_IsNumber(temperature) && cJSON_IsNumber(code)) {
            snprintf(text, sizeof(text), "%s %ld°C", sky(code->valueint), lround(temperature->valuedouble));
            weather = text;
            const auto time = stringValue(field(current, "time"));
            if (time.size() >= 16) weather_time = time.substr(11, 5);
        }
        if (cJSON_IsNumber(low) && cJSON_IsNumber(high)) {
            snprintf(text, sizeof(text), "%ld ~ %ld°C", lround(low->valuedouble), lround(high->valuedouble));
            range = text;
        }
        const auto speed = field(current, "wind_speed_10m");
        const auto direction = field(current, "wind_direction_10m");
        if (cJSON_IsNumber(speed) && std::isfinite(speed->valuedouble) && speed->valuedouble >= 0) {
            // Lower bounds of Beaufort forces 1 to 12 in metres per second.
            constexpr std::array<double, 12> bounds{0.3,1.6,3.4,5.5,8.0,10.8,13.9,17.2,20.8,24.5,28.5,32.7};
            const int force = std::upper_bound(bounds.begin(), bounds.end(), speed->valuedouble) - bounds.begin();
            const char* from = "";
            constexpr const char* directions[]{"北","东北","东","东南","南","西南","西","西北"};
            if (force > 0 && cJSON_IsNumber(direction) && direction->valuedouble >= 0 && direction->valuedouble <= 360) {
                from = directions[static_cast<int>((direction->valuedouble + 22.5) / 45) % 8];
            }
            snprintf(text, sizeof(text), "%s %d级", from, force);
            wind = *from ? text : text + 1;
        }
    }

    raw.clear();
    if (get(air_url, "Air quality", raw)) {
        auto json = parse(raw);
        const auto aqi = field(field(json.get(), "current"), "us_aqi");
        if (cJSON_IsNumber(aqi) && aqi->valuedouble >= 0 && aqi->valuedouble < 1000) {
            air = std::to_string(lround(aqi->valuedouble));
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    weather_ = std::move(weather);
    weather_range_ = std::move(range);
    weather_time_ = std::move(weather_time);
    wind_ = std::move(wind);
    air_quality_ = std::move(air);
}
void Desktop::Poll() {
    int64_t next_inbox = 0, next_weather = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        wifi_ap_record_t ap{};
        if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK ||
            Application::GetInstance().GetDeviceState() != kDeviceStateIdle) continue;

        int64_t now = esp_timer_get_time() / 1000000;
        if (now >= next_inbox) {
            next_inbox = now + InboxIntervalSeconds;
            std::string raw;
            if (get(feed_url, "Inbox", raw)) Merge(raw);
        }
        now = esp_timer_get_time() / 1000000;
        if (now >= next_weather && Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
            next_weather = now + WeatherIntervalSeconds;
            RefreshWeather();
        }
    }
}
size_t Desktop::Selected() const{
    for(size_t i=0;i<snapshot_.size();++i)if(snapshot_[i].id==selection_)return i;
    return 0;
}
bool Desktop::Press(DeskKey key){
    std::lock_guard<std::mutex> lock(mutex_);
    if (key == DeskKey::Boot && (ringing_[0] || ringing_[1])) {
        try {
            StoreDeadline(ringing_[0] ? 0 : 1, 0);
        } catch (const std::exception& e) {
            ESP_LOGE("Reminders", "%s", e.what());
        }
        return true;
    }
    if(Application::GetInstance().GetDeviceState()!=kDeviceStateIdle)return false;
    bool list=page_==Page::List||page_==Page::Detail;
    if(key==DeskKey::Calendar)page_=page_==Page::Month?Page::Home:Page::Month;
    else if(key==DeskKey::List)page_=list?Page::Home:Page::List;
    else if(key==DeskKey::Boot && list){
        page_=page_==Page::Detail?Page::List:snapshot_.empty()?Page::Home:Page::Detail;
    }else if(key==DeskKey::Boot && page_==Page::Home && !pending_.empty()){
        acknowledged_.push_back(pending_.front().id);
        if(acknowledged_.size()>100)acknowledged_.erase(acknowledged_.begin());
        pending_.erase(pending_.begin());
        if (pending_.empty()) inbox_chime_ = false;
        Save();
    }else if(list && (key==DeskKey::Prev||key==DeskKey::Next)){
        if(!snapshot_.empty()){
            const size_t n=snapshot_.size(),offset=key==DeskKey::Next?1:n-1;
            selection_=snapshot_[(Selected()+offset)%n].id;
        }
    }else return false;
    page_tick_=lv_tick_get();return true;
}
void Desktop::Start(Display* display, std::function<void()> wake_display){
    wake_display_ = std::move(wake_display);
    display_=display;Restore();setenv("TZ","CST-8",1);tzset();
    RegisterReminders();
    {
        DisplayLockGuard guard(display_);
        panel_=lv_obj_create(lv_screen_active());lv_obj_remove_style_all(panel_);
        lv_obj_set_size(panel_,240,240);lv_obj_set_style_bg_color(panel_,lv_color_hex(0x102825),0);
        lv_obj_set_style_bg_opa(panel_,LV_OPA_COVER,0);lv_obj_remove_flag(panel_,LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(panel_,LV_OBJ_FLAG_HIDDEN);
        header_=label(panel_,10,6,224,26,0xa8c9b8,&font_puhui_20_4);
        title_=label(panel_,10,39,222,28,0xe4bc78,&font_puhui_20_4);
        body_=label(panel_,10,74,220,130,0xf7f5da,&font_puhui_20_4);
        hint_=label(panel_,10,209,226,29,0xa8c9b8,&font_puhui_20_4);
        calendar_ = lv_obj_create(panel_);
        lv_obj_remove_style_all(calendar_);
        lv_obj_set_pos(calendar_, 4, 44);
        lv_obj_set_size(calendar_, 232, 161);
        lv_obj_remove_flag(calendar_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(calendar_, LV_OBJ_FLAG_HIDDEN);
        const char* weekdays[] = {"一","二","三","四","五","六","日"};
        for (int col = 0; col < 7; ++col) {
            auto day = label(calendar_, col*33, 0, 31, 24, 0xa8c9b8, &font_puhui_20_4);
            lv_label_set_text(day, weekdays[col]);
            lv_obj_set_style_text_align(day, LV_TEXT_ALIGN_CENTER, 0);
        }
        for (size_t i = 0; i < dates_.size(); ++i) {
            auto day = label(calendar_, (i%7)*33+2, 26+(i/7)*22, 27, 21, 0xf7f5da, &lv_font_montserrat_14);
            lv_obj_set_style_text_align(day, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_pad_top(day, 2, 0);
            lv_obj_set_style_radius(day, 7, 0);
            lv_obj_set_style_bg_color(day, lv_color_hex(0xe4bc78), 0);
            dates_[i] = day;
        }
        BuildClock();
        lv_timer_create([](lv_timer_t* t){static_cast<Desktop*>(lv_timer_get_user_data(t))->Tick();},200,this);
    }
    xTaskCreate([](void* arg){static_cast<Desktop*>(arg)->Poll();},"desk-net",8192,this,2,nullptr);
}
void Desktop::BuildClock() {
    constexpr int paper = 0xf6f1e7, ink = 0x202827, muted = 0x53615c;
    constexpr int cream = 0xf8f4ec, amber = 0xf5bd84, dim = 0xb9c6bf;
    face_ = lv_obj_create(panel_);
    lv_obj_remove_style_all(face_);
    lv_obj_set_size(face_, 240, 240);
    lv_obj_remove_flag(face_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(face_, lv_color_hex(paper), 0);
    lv_obj_set_style_bg_opa(face_, LV_OPA_COVER, 0);
    lv_obj_add_flag(face_, LV_OBJ_FLAG_HIDDEN);

    date_label_ = label(face_, 0, 20, 240, 25, muted, &font_puhui_20_4);
    lv_obj_set_style_text_align(date_label_, LV_TEXT_ALIGN_CENTER, 0);
    time_label_ = label(face_, 0, 50, 240, 60, ink, &lv_font_montserrat_48);
    lv_obj_set_style_text_align(time_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_letter_space(time_label_, 3, 0);

    auto band = lv_obj_create(face_);
    lv_obj_remove_style_all(band);
    lv_obj_remove_flag(band, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(band, 0, 122);
    lv_obj_set_size(band, 240, 118);
    lv_obj_set_style_bg_color(band, lv_color_hex(ink), 0);
    lv_obj_set_style_bg_opa(band, LV_OPA_COVER, 0);
    lv_label_set_text(label(band, 13, 9, 100, 25, cream, &font_puhui_20_4), "北京朝阳");
    weather_label_ = label(band, 111, 9, 116, 25, cream, &font_puhui_20_4);
    range_label_ = label(band, 111, 38, 116, 19, dim, &lv_font_montserrat_14);
    weather_time_label_ = label(band, 13, 38, 100, 19, dim, &lv_font_montserrat_14);
    lv_obj_set_style_text_align(weather_label_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_align(range_label_, LV_TEXT_ALIGN_RIGHT, 0);

    auto divider = lv_obj_create(band);
    lv_obj_remove_style_all(divider);
    lv_obj_set_pos(divider, 13, 64);
    lv_obj_set_size(divider, 214, 1);
    lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(divider, lv_color_hex(0x53615c), 0);
    lv_label_set_text(label(band, 13, 73, 100, 18, dim, &lv_font_montserrat_14), "US AQI");
    air_label_ = label(band, 13, 91, 100, 25, amber, &font_puhui_20_4);
    lv_label_set_text(label(band, 129, 70, 98, 25, dim, &font_puhui_20_4), "风力");
    wind_label_ = label(band, 129, 91, 98, 25, cream, &font_puhui_20_4);
}
void Desktop::UpdateClock(const tm& date, bool synced, const char* time) {
    constexpr const char* days[] = {"日","一","二","三","四","五","六"};
    char buf[64] = "等待校时";
    if (synced) snprintf(buf, sizeof(buf), "%d月%d日  周%s", date.tm_mon + 1, date.tm_mday, days[date.tm_wday]);
    lv_label_set_text(date_label_, buf);
    lv_label_set_text(time_label_, time);
    lv_label_set_text(weather_label_, weather_.c_str());
    lv_label_set_text(range_label_, weather_range_.c_str());
    lv_label_set_text(weather_time_label_, weather_time_.c_str());
    lv_label_set_text(air_label_, air_quality_.c_str());
    lv_label_set_text(wind_label_, wind_.c_str());
}
void Desktop::UpdateCalendar(const tm& date) {
    const int key = date.tm_year * 366 + date.tm_yday;
    if (calendar_day_ == key) return;
    calendar_day_ = key;
    const int first = ((date.tm_wday - (date.tm_mday-1)%7 + 13) % 7);
    tm end = date;
    ++end.tm_mon;
    end.tm_mday = 0;
    mktime(&end);
    for (size_t i = 0; i < dates_.size(); ++i) {
        const int day = static_cast<int>(i) - first + 1;
        const bool today = day == date.tm_mday;
        auto cell = dates_[i];
        const std::string number = day >= 1 && day <= end.tm_mday ? std::to_string(day) : "";
        lv_label_set_text(cell, number.c_str());
        lv_obj_set_style_text_color(cell, lv_color_hex(today ? 0x102825 : 0xf7f5da), 0);
        lv_obj_set_style_bg_opa(cell, today ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}
void Desktop::Tick(){
    std::unique_lock<std::mutex> lock(mutex_,std::try_to_lock);
    if(!lock.owns_lock())return;
    CheckReminders();
    const bool ringing = ringing_[0] || ringing_[1];
    if (!ringing && Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
        lv_obj_add_flag(panel_, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    const uint32_t elapsed=lv_tick_elaps(page_tick_);
    if(page_==Page::Month && elapsed>=20000)page_=Page::Home;
    std::string head,title,body,hint,clock;
    time_t now=time(nullptr);tm local{};localtime_r(&now,&local);bool synced=local.tm_year>=125;
    char buf[160],hm[8]="--:--";if(synced)strftime(hm,sizeof(hm),"%H:%M",&local);
    bool alert=page_==Page::Home && !pending_.empty();
    bool month=!ringing && page_==Page::Month;
    if (ringing) {
        head = hm;
        title = ringing_[0] ? "闹钟" : "倒计时";
        body = "时间到了";
        hint = "按 BOOT 停止";
    } else if(month){
        head="月历";hint="双击音量＋返回";
        if(synced){
            snprintf(buf,sizeof(buf),"%d 年 %d 月",local.tm_year+1900,local.tm_mon+1);head=buf;
            UpdateCalendar(local);

        }else title="等待校时";
    }else if(page_==Page::List){
        snprintf(buf,sizeof(buf),"消息列表   %u 条",(unsigned)snapshot_.size());head=buf;
        if(snapshot_.empty())body=have_snapshot_?"当前没有消息":"等待同步";
        else{
            size_t i=Selected();title=wrap(snapshot_[i].title,10)[0];
            size_t start=i/3*3;
            for(size_t r=start;r<std::min(start+3,snapshot_.size());++r)
                body+=(r==i?"> ":"  ")+wrap(snapshot_[r].text,9)[0]+"\n";
        }
        hint="双击音量－返回";
    }else if(alert||page_==Page::Detail){
        const auto& m=alert?pending_.front():snapshot_.at(Selected());
        snprintf(buf,sizeof(buf),"%s  %s %u",hm,alert?"待确认":"消息",(unsigned)(alert?pending_.size():Selected()+1));head=buf;
        title=wrap(m.title,10)[0];const auto lines=wrap(m.text,10);
        const size_t rows = alert && pending_.size()>1 ? 3 : 4;
        size_t start=(elapsed/5000%((lines.size()+rows-1)/rows))*rows;
        for(size_t i=start;i<std::min(start+rows,lines.size());++i){if(i>start)body+='\n';body+=lines[i];}
        if (alert && pending_.size()>1) body+="\n下一条 "+wrap(pending_[1].title,7)[0];
        hint=alert?"BOOT 确认当前提醒":"BOOT 返回列表";
    }else{
        clock=hm;
        head=std::to_string(local.tm_year)+"/"+std::to_string(local.tm_yday);
        body=weather_;
        hint=weather_range_+"\n"+weather_time_+"\n"+air_quality_+"\n"+wind_;
    }
    std::string render=head+'\n'+title+'\n'+body+'\n'+hint+'\n'+clock;
    lv_obj_remove_flag(panel_,LV_OBJ_FLAG_HIDDEN);
    if(render==last_render_)return;
    last_render_=std::move(render);
    if(!clock.empty()){
        UpdateClock(local,synced,hm);
        lv_obj_remove_flag(face_,LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_add_flag(face_,LV_OBJ_FLAG_HIDDEN);
    if(month && synced) lv_obj_remove_flag(calendar_,LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(calendar_,LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(body_,month?68:74);
    lv_obj_set_height(body_,month?139:130);
    lv_obj_set_style_text_font(body_,month?&lv_font_montserrat_14:&font_puhui_20_4,0);
    lv_label_set_text(header_,head.c_str());lv_label_set_text(title_,title.c_str());
    lv_label_set_text(body_,body.c_str());lv_label_set_text(hint_,hint.c_str());
}

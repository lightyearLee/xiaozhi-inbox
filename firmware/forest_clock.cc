#include "forest_clock.h"
#include "calendar_events.h"
#include "font_awesome_symbols.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif

LV_FONT_DECLARE(font_puhui_20_4);
LV_FONT_DECLARE(font_awesome_20_4);
LV_FONT_DECLARE(clock_digits);

#ifdef ESP_PLATFORM
extern const uint8_t art[] asm("_binary_forest_clock_bin_start");
#else
extern const uint8_t art[] asm("_desktop_pixels");
#endif

namespace {
constexpr int Cream = 0xfff4d6, Mint = 0x85f6bf, Amber = 0xffce73, Ink = 0x061625;
int SkySlot(int hour) {
    return hour<6 || hour>=19 ? 3 : hour<9 ? 0 : hour<17 ? 1 : 2;
}
constexpr int CellWidth = 42;
constexpr int SceneBytes = 512 + 240*240;
constexpr int IconBytes = 24*24*4;
constexpr const char* Weekdays[] = {"一","二","三","四","五","六","日"};

lv_obj_t* Panel(lv_obj_t* parent, int x, int y, int w, int h, int color = -1, int radius = 0) {
    auto o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    if (color >= 0) {
        lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(o, radius, 0);
    }
    return o;
}

lv_obj_t* Text(lv_obj_t* parent, int x, int y, int width, const char* value = "",
               int color = Cream, const lv_font_t* font = &font_puhui_20_4,
               lv_text_align_t align = LV_TEXT_ALIGN_CENTER) {
    auto o = lv_label_create(parent);
    lv_obj_set_pos(o,x,y);
    lv_obj_set_width(o,width);
    lv_obj_set_style_text_color(o,lv_color_hex(color),0);
    lv_obj_set_style_text_align(o,align,0);
    lv_obj_set_style_text_font(o,font,0);
    lv_label_set_long_mode(o,LV_LABEL_LONG_CLIP);
    lv_label_set_text(o,value);
    return o;
}

void Visible(lv_obj_t* o, bool show) {
    if (show == lv_obj_has_flag(o,LV_OBJ_FLAG_HIDDEN)) {
        if (show) lv_obj_remove_flag(o,LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(o,LV_OBJ_FLAG_HIDDEN);
    }
}

void Set(lv_obj_t* o, const char* value) {
    if (strcmp(lv_label_get_text(o),value)) lv_label_set_text(o,value);
}

void Image(lv_image_dsc_t& image, const uint8_t* data, int side, lv_color_format_t format, int stride) {
    image.header.magic = LV_IMAGE_HEADER_MAGIC;
    image.header.cf = format;
    image.header.w = side;
    image.header.h = side;
    image.header.stride = stride;
    image.data_size = stride * side;
    image.data = data;
}

int Icon(int code) {
    if (code < 0 || code > 99) return -1;
    if (code == 0) return 0;
    if (code <= 2) return 1;
    if (code == 3) return 2;
    if (code == 45 || code == 48) return 3;
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) return 5;
    return code >= 95 ? 6 : 4;
}

int AirColor(int aqi) {
    if (aqi < 0) return Cream;
    if (aqi <= 50) return Mint;
    if (aqi <= 100) return 0xffea75;
    if (aqi <= 150) return 0xffb05b;
    if (aqi <= 200) return 0xff8a82;
    if (aqi <= 300) return 0xe7a6ff;
    return 0xff9ec2;
}
} // namespace

void ForestClock::Build(lv_obj_t* parent) {
    root_ = Panel(parent,0,0,240,240,0x09213a);
    Visible(root_,false);
    scene_ = lv_image_create(root_);
    // Decode once per time slot, avoiding an ARGB frame allocation on every LVGL redraw.
#ifdef ESP_PLATFORM
    auto pixels = static_cast<uint8_t*>(heap_caps_malloc(240*240*2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
    static uint8_t pixels[240*240*2];
#endif
    Image(landscape_,pixels,240,LV_COLOR_FORMAT_RGB565,480);
    for (size_t i=0; i<sprites_.size(); ++i)
        Image(sprites_[i],art + 4*SceneBytes + i*IconBytes,24,LV_COLOR_FORMAT_ARGB8888,96);

    wifi_ = Text(root_,6,4,27,"",Cream,&font_awesome_20_4);
    heading_ = Text(root_,32,2,143);
    case_ = Panel(root_,185,3,46,21,Cream,4);
    tip_ = Panel(root_,232,9,3,9,Cream,1);
    auto inside = Panel(case_,2,2,CellWidth,17,Ink);
    level_ = Text(inside,0,0,CellWidth,"--",Cream,&lv_font_montserrat_14);
    // Both text layers have the same origin. Only the upper layer is clipped to the fill.
    fill_ = Panel(inside,0,0,CellWidth,17,Cream);
    inverse_ = Text(fill_,0,0,CellWidth,"",Ink,&lv_font_montserrat_14);
    bolt_ = lv_image_create(root_);
    lv_image_set_src(bolt_,&sprites_[7]);
    lv_obj_set_pos(bolt_,166,1);

    clock_ = Panel(root_,0,0,240,240);
    moon_ = Text(root_,4,26,232,"",Amber);
    time_ = Text(clock_,0,53,240,"--:--",Cream,&clock_digits);
    lv_obj_set_style_text_letter_space(time_,3,0);
    Text(clock_,11,122,20,FONT_AWESOME_LOCATION,Cream,&font_awesome_20_4);
    Text(clock_,33,120,88,"北京朝阳",Cream,&font_puhui_20_4,LV_TEXT_ALIGN_LEFT);
    stamp_ = Text(clock_,127,124,98,"",Cream,&lv_font_montserrat_14,LV_TEXT_ALIGN_RIGHT);
    reminder_ = Text(clock_,127,124,98,"",Mint,&lv_font_montserrat_14,LV_TEXT_ALIGN_RIGHT);
    auto rule = Panel(clock_,119,149,1,44,Cream);
    lv_obj_set_style_bg_opa(rule,LV_OPA_50,0);
    for (int i=0; i<2; ++i) {
        const int x = i ? 126 : 7;
        Text(clock_,x,147,41,i ? "明日" : "今日");
        icons_[i] = lv_image_create(clock_);
        lv_obj_set_pos(icons_[i],x+42,147);
        conditions_[i] = Text(clock_,x+67,147,43,"",Cream,i ? &font_puhui_20_4 : &lv_font_montserrat_20);
        lv_obj_set_y(conditions_[i], i ? 147 : 148);
        ranges_[i] = Text(clock_,x,175,108,"",Cream,&lv_font_montserrat_14);
    }
    air_ = Text(clock_,3,194,116,"",Mint,&lv_font_montserrat_20);
    wind_ = Text(clock_,122,193,106);
    month_ = Panel(root_,0,26,240,214);
    for (int col=0; col<7; ++col)
        Text(month_,4+33*col,2,33,Weekdays[col],col>=5 ? Mint : Cream);
    auto line = Panel(month_,8,27,224,1,Cream);
    lv_obj_set_style_bg_opa(line,LV_OPA_40,0);
    for (size_t i=0; i<dates_.size(); ++i) {
        const int x=9+(i%7)*33, y=29+(i/7)*22;
        auto day = Text(month_,x,y,25,"",Cream,&lv_font_montserrat_20);
        lv_obj_set_height(day,22);
        lv_obj_set_style_pad_top(day,-1,0);
        lv_obj_set_style_bg_color(day,lv_color_hex(Amber),0);
        lv_obj_set_style_radius(day,LV_RADIUS_CIRCLE,0);
        dates_[i]=day;
        marks_[i]=Panel(month_,x+25,y+1,3,3,Amber,LV_RADIUS_CIRCLE);
    }
    auto footer=Panel(month_,38,184,164,26,Ink,10);
    lv_obj_set_style_bg_opa(footer,LV_OPA_70,0);
    month_hint_=Text(footer,0,0,164,"",Cream);
    Visible(month_,false);
}

// Both views use the same persistent RGB565 pixels. Only the visible
// view selects the scene. The calendar masks sky details behind its grid.
bool ForestClock::AttachDialogue(lv_obj_t* container) {
    if (!container || !landscape_.data) return false;
    dialogue_ = container;
    Dialogue(time(nullptr));
    lv_obj_set_style_bg_image_src(container, &landscape_, 0);
    lv_obj_set_style_bg_image_opa(container, LV_OPA_COVER, 0);
    return true;
}

void ForestClock::Dialogue(time_t now) {
    if (!dialogue_ || (dialogue_minute_ == now/60 && theme_ >= 0 && theme_ < 4)) return;
    dialogue_minute_ = now/60;
    tm local{};
    localtime_r(&now, &local);
    Background(SkySlot(local.tm_year >= 125 ? local.tm_hour : 0));
}

void ForestClock::Background(int theme) {
    if (theme == theme_ || !landscape_.data) return;
    theme_ = theme;
    const auto* palette = art + SceneBytes*(theme%4);
    auto* out = const_cast<uint8_t*>(landscape_.data);
    for (int i=0; i<240*240; ++i) {
        const int x=i%240, y=i/240;
        const bool margin = (theme>=4 && y<207) || (y>=26 && y<51 && x>31 && x<210);
        const unsigned offset=2*palette[512+(margin ? y*240+114 : i)];
        out[2*i]=palette[offset];
        out[2*i+1]=palette[offset+1];
    }
    lv_image_set_src(scene_,&landscape_);
    lv_obj_invalidate(scene_);
    if (dialogue_ && theme < 4) lv_obj_invalidate(dialogue_);
}

void ForestClock::Battery(int percent, bool charging) {
    if (percent < 0 || percent > 100) percent=-1;
    if (last_level_ == percent && last_charge_ == charging) return;
    last_level_=percent;
    last_charge_=charging;
    auto tint=lv_color_hex(charging ? Mint : percent >= 0 && percent <= 20 ? 0xff9785 : Cream);
    for (auto part : {case_,tip_,fill_}) lv_obj_set_style_bg_color(part,tint,0);
    lv_obj_set_style_text_color(level_,tint,0);
    char value[8]="--";
    if (percent >= 0) snprintf(value,sizeof(value),"%d%%",percent);
    Set(level_,value);
    Set(inverse_,value);
    Visible(bolt_,charging);
    Visible(fill_,percent>0);
    if (percent>0) lv_obj_set_width(fill_,std::max(1,(CellWidth*percent+50)/100));
}

void ForestClock::Calendar(const tm& date) {
    const int first = (date.tm_wday - (date.tm_mday-1)%7 + 13)%7;
    tm last=date;
    last.tm_mon++;
    last.tm_mday=0;
    mktime(&last);
    for (size_t i=0; i<dates_.size(); ++i) {
        const int day = int(i) - first + 1;
        bool valid = day>=1 && day<=last.tm_mday;
        Visible(dates_[i],valid);
        bool event = false;
        if (valid) {
            tm local=date;
            local.tm_yday += day-date.tm_mday;
            local.tm_mday = day;
            event = !calendar_events::GregorianFestival(local).empty() ||
                    !calendar_events::LunarFestival(lunar_calendar::FromLocalDate(local)).empty() ||
                    !calendar_events::SolarTerm(local).empty();
            const bool today = day==date.tm_mday;
            auto cell=dates_[i];
            Set(cell,std::to_string(day).c_str());
            lv_obj_set_style_text_color(cell,lv_color_hex(today ? Ink : i%7>=5 ? Mint : Cream),0);
            lv_obj_set_style_bg_opa(cell,today ? LV_OPA_COVER : LV_OPA_TRANSP,0);
        }
        Visible(marks_[i],event);
    }
}

void ForestClock::Weather(const tm& date, time_t now, const DeskForecast& w) {
    char today[16], tomorrow[16];
    strftime(today,sizeof(today),"%Y-%m-%d",&date);
    tm next=date;
    ++next.tm_mday;
    mktime(&next);
    strftime(tomorrow,sizeof(tomorrow),"%Y-%m-%d",&next);
    const bool current = w.day == today;
    const bool forecast = w.next_day == tomorrow;
    auto stale = [now](time_t at){return at>0 && now-at>=5400;};
    std::string stamp = current ? w.observation : "--:--";
    if (current && stale(w.updated)) stamp += " !";
    Set(stamp_,stamp.c_str());
    for (int i=0;i<2;++i) {
        const bool available = i ? forecast : current;
        const int icon = available ? Icon(i ? w.next_code : w.code) : -1;
        Visible(icons_[i],icon>=0);
        if (icon>=0) lv_image_set_src(icons_[i],&sprites_[icon]);
        const auto& text = i ? w.next_sky : w.temperature;
        if (!i) {
            const bool small = lv_text_get_width(text.c_str(),text.size(),&lv_font_montserrat_20,0)>43;
            lv_obj_set_style_text_font(conditions_[i],small ? &lv_font_montserrat_14 : &lv_font_montserrat_20,0);
            lv_obj_set_y(conditions_[i],small ? 151 : 148);
        }
        Set(conditions_[i],available ? text.c_str() : "--");
        auto range = i ? w.next_range : w.range;
        if (i && stale(w.next_updated)) range += " !";
        Set(ranges_[i],available && !range.empty() ? range.c_str() : "--");
    }
    auto air = std::string("US AQI ") + (w.aqi<0 ? "--" : std::to_string(w.aqi));
    if (stale(w.air_updated)) air += "!";
    // Keep the US scale and stale marker legible without crossing into the wind column.
    const auto width=lv_text_get_width(air.c_str(),air.size(),&lv_font_montserrat_20,0);
    lv_obj_set_style_text_letter_space(air_,width>116 ? -1 : 0,0);
    Set(air_,air.c_str());
    lv_obj_set_style_text_color(air_,lv_color_hex(AirColor(w.aqi)),0);
    Set(wind_,current && !w.wind.empty() ? w.wind.c_str() : "--");
}

void ForestClock::Show(const tm& date, bool synced, time_t now, const DeskForecast& w,
                       bool month, int battery, bool charging, const std::string& reminder) {
    Visible(root_,true);
    Battery(battery,charging);
    const int key=synced ? date.tm_year*366+date.tm_yday : -1;
    const bool change = key!=date_key_ || calendar_!=month;
    if (change) {
        date_key_=key;
        calendar_=month;
        Visible(clock_,!month);
        Visible(month_,month && synced);
        char heading[64]="等待校时";
        if (synced && month) {
            snprintf(heading,sizeof(heading),"%d年%d月",date.tm_year+1900,date.tm_mon+1);
            Calendar(date);
            month_since_=lv_tick_get();
            phase_=-1;
        } else if (synced) {
            snprintf(heading,sizeof(heading),"%d月%d日 周%s",date.tm_mon+1,date.tm_mday,Weekdays[(date.tm_wday+6)%7]);
        }
        if (synced && !month && lv_text_get_width(heading,strlen(heading),&font_puhui_20_4,0)>140)
            snprintf(heading,sizeof(heading),"%d/%d 周%s",date.tm_mon+1,date.tm_mday,Weekdays[(date.tm_wday+6)%7]);
        Set(heading_,heading);
        lv_obj_set_y(moon_,month ? 186 : 26);
        std::string caption = synced ? calendar_events::Format(date) : "";
        if (caption.find("农历") == 0 && caption.find(' ') != std::string::npos)
            caption.erase(0,strlen("农历"));
        if (lv_text_get_width(caption.c_str(),caption.size(),&font_puhui_20_4,0)>230)
            caption.erase(std::remove(caption.begin(),caption.end(),' '),caption.end());
        Set(moon_,caption.c_str());
    }
    const int minute=synced ? date.tm_hour*60+date.tm_min : -1;
    Background(SkySlot(synced ? date.tm_hour : 0) + (month ? 4 : 0));
    if (month) {
        int phase=(lv_tick_elaps(month_since_)/5000)%2;
        if (phase!=phase_) {
            phase_=phase;
            Set(month_hint_,phase ? "长按 BOOT 更新" : "双击音量+返回");
        }
    } else {
        const bool time_change = change || minute_!=minute;
        if (time_change) {
            char hm[8]="--:--";
            if (synced) strftime(hm,sizeof(hm),"%H:%M",&date);
            Set(time_,hm);
        }
        if (time_change || w.updated!=weather_stamp_ || w.next_updated!=next_stamp_ || w.air_updated!=air_stamp_) {
            Weather(date,now,w);
            weather_stamp_=w.updated;
            next_stamp_=w.next_updated;
            air_stamp_=w.air_updated;
        }
    }
    Visible(stamp_,reminder.empty());
    Visible(reminder_,!reminder.empty());
    if (!reminder.empty()) Set(reminder_,reminder.c_str());
    minute_=minute;
}

void ForestClock::Hide() {
    Visible(root_,false);
}

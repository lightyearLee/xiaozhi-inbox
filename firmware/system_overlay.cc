#include "system_overlay.h"
#include "forest_theme.h"
#include <esp_timer.h>
#include <cstdio>
#include <mutex>

namespace {
struct Notice {
    SystemOverlay::Kind kind;
    int value;
    const char* text; // Only literals are posted by the board and desktop.
    int64_t until;
};
Notice latest{};
std::mutex notice_mutex;

int Priority(SystemOverlay::Kind kind) {
    using Kind=SystemOverlay::Kind;
    switch (kind) {
        case Kind::Failure: return 3;
        case Kind::LowBattery: return 2;
        case Kind::Connected: return 0;
        default: return 1;
    }
}
}

void SystemOverlay::Post(Kind kind,int value,const char* text) {
    const auto now=esp_timer_get_time();
    std::lock_guard<std::mutex> lock(notice_mutex);
    if (latest.until>now && Priority(latest.kind)>Priority(kind)) return;
    const int duration=kind==Kind::Failure ? 2500 : kind==Kind::Rotation ? 1000 : 1500;
    latest={kind,value,text,now+duration*1000};
}

void SystemOverlay::Build(lv_obj_t* parent) {
    using namespace Forest;
    root_=Surface(parent,12,174,216,36,Ink,6);
    label_=Label(root_,4,4,208,Cream,LV_TEXT_ALIGN_CENTER);
    bar_=lv_bar_create(root_);
    lv_obj_set_size(bar_,180,3);
    lv_obj_set_pos(bar_,18,28);
    lv_obj_set_style_bg_color(bar_,lv_color_hex(Card),LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar_,lv_color_hex(Mint),LV_PART_INDICATOR);
    offline_=Label(parent,0,222,240,Sky,LV_TEXT_ALIGN_CENTER,&lv_font_montserrat_14);
    Text(offline_,"Wi-Fi offline");
    Show(false,nullptr,false);
}

void SystemOverlay::Show(bool allowed,const char* network_error,bool offline) {
    using namespace Forest;
    Visible(offline_,allowed && offline);
    if (!allowed) {
        Visible(root_,false);
        return;
    }
    Notice current;
    {
        std::lock_guard<std::mutex> lock(notice_mutex);
        current=latest;
    }
    const bool live=current.until>esp_timer_get_time();
    Visible(root_,network_error || live);
    if (!network_error && !live) return;

    char line[80];
    bool volume=false;
    if (network_error) snprintf(line,sizeof(line),"%s",network_error);
    else switch (current.kind) {
        case Kind::Volume:
            volume=true;
            if (current.value) snprintf(line,sizeof(line),"音量 %d",current.value);
            else snprintf(line,sizeof(line),"已静音");
            break;
        case Kind::Rotation: snprintf(line,sizeof(line),"已旋转 %d°",current.value); break;
        case Kind::Standby: snprintf(line,sizeof(line),"%s",current.value ? "省电模式已开启" : "省电模式已关闭"); break;
        case Kind::LowBattery: snprintf(line,sizeof(line),"电量低，请充电"); break;
        case Kind::Connected: snprintf(line,sizeof(line),"Wi-Fi 已恢复"); break;
        case Kind::Failure: snprintf(line,sizeof(line),"%s",current.text ? current.text : "操作失败"); break;
    }
    Text(label_,line);
    Visible(bar_,volume);
    if (volume) lv_bar_set_value(bar_,current.value,LV_ANIM_OFF);
}

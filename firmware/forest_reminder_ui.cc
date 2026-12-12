#include "forest_reminder_ui.h"
#include "forest_theme.h"
#include "font_awesome_symbols.h"
#include <algorithm>
#include <cstdio>

LV_FONT_DECLARE(font_awesome_20_4);

std::string CountdownText(unsigned seconds, bool compact) {
    char value[24];
    if (compact && seconds>=86400) snprintf(value,sizeof(value),"%ud %uh",seconds/86400,(seconds/3600)%24);
    else if (seconds>=3600) snprintf(value,sizeof(value),"%u:%02u:%02u",seconds/3600,(seconds/60)%60,seconds%60);
    else snprintf(value,sizeof(value),"%02u:%02u",seconds/60,seconds%60);
    return value;
}

void ForestReminderUi::Build(lv_obj_t* parent) {
    using namespace Forest;
    root_=Surface(parent,0,0,240,240,Night);
    title_=Label(root_,9,8,222,Gold,LV_TEXT_ALIGN_CENTER);
    arc_=lv_arc_create(root_);
    lv_obj_set_size(arc_,152,152);
    lv_obj_set_pos(arc_,44,43);
    lv_arc_set_rotation(arc_,270);
    lv_arc_set_bg_angles(arc_,0,360);
    lv_arc_set_range(arc_,0,1000);
    lv_obj_set_style_arc_width(arc_,7,LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc_,7,LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc_,lv_color_hex(Card),LV_PART_MAIN);
    lv_obj_remove_style(arc_,nullptr,LV_PART_KNOB);
    lv_obj_remove_flag(arc_,LV_OBJ_FLAG_CLICKABLE);
    clock_=Label(root_,10,91,220,Cream,LV_TEXT_ALIGN_CENTER,&lv_font_montserrat_48);
    days_=Label(root_,10,143,220,Sky,LV_TEXT_ALIGN_CENTER);
    badge_=Surface(root_,92,41,56,39,Gold,13);
    static const lv_point_precise_t mark[]={{6,23},{10,19},{10,9},{12,5},{16,3},{20,3},
        {24,5},{26,9},{26,19},{30,23},{6,23},{15,23},{15,27},{21,27},{21,23}};
    auto* emblem=lv_line_create(badge_);
    lv_line_set_points(emblem,mark,sizeof(mark)/sizeof(mark[0]));
    lv_obj_set_pos(emblem,10,4);
    lv_obj_set_style_line_color(emblem,lv_color_hex(Ink),0);
    lv_obj_set_style_line_width(emblem,2,0);
    foot_=Label(root_,8,211,224,Mint,LV_TEXT_ALIGN_CENTER);
    Hide();
}

void ForestReminderUi::Timer(unsigned remaining,unsigned total) {
    using namespace Forest;
    Visible(root_,true);
    Visible(badge_,false);
    Visible(arc_,total>0);
    if (remaining==last_remaining_ && total==last_total_) return;
    last_remaining_=remaining;
    last_total_=total;
    Text(title_,"倒计时");
    const auto color=remaining<=10 ? Coral : remaining<=60 ? Gold : Mint;
    lv_obj_set_style_arc_color(arc_,lv_color_hex(color),LV_PART_INDICATOR);
    if (total) lv_arc_set_value(arc_,1000*std::min(remaining,total)/total);
    const auto value=CountdownText(remaining>=86400 ? remaining%86400 : remaining);
    lv_obj_set_style_text_font(clock_,value.size()>5 ? &lv_font_montserrat_28 : &lv_font_montserrat_48,0);
    Text(clock_,value.c_str());
    char text[64]{};
    if (remaining>=86400) snprintf(text,sizeof(text),"%u 天",remaining/86400);
    Text(days_,text);
    if (total) {
        snprintf(text,sizeof(text),"总时长 %s",CountdownText(total,true).c_str());
        Text(foot_,text);
    } else Text(foot_,"剩余时间");
}

void ForestReminderUi::Ring(bool alarm,const char* time,bool save_failed) {
    using namespace Forest;
    last_remaining_=~0u;
    Visible(root_,true);
    Visible(arc_,false);
    Visible(badge_,true);
    lv_obj_set_style_bg_color(badge_,lv_color_hex(alarm ? Gold : Coral),0);
    Text(title_,alarm ? "闹钟" : "倒计时结束");
    lv_obj_set_style_text_font(clock_,&lv_font_montserrat_48,0);
    Text(clock_,time);
    Text(days_,alarm ? "该起身啦" : "时间到了");
    Text(foot_,save_failed ? "保存失败，按键重试" : "按 BOOT 停止");
}

void ForestReminderUi::Hide() {
    Forest::Visible(root_,false);
}

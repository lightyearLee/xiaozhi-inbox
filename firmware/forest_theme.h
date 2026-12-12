#pragma once
#include "lvgl.h"
#include <cstring>

LV_FONT_DECLARE(font_puhui_20_4);

namespace Forest {
inline constexpr unsigned Cream=0xfff4d6, Mint=0x54e2b9, Gold=0xffcb72, Sky=0xa6d8f4;
inline constexpr unsigned Night=0x09213a, Ink=0x102825, Card=0x163850, Coral=0xff8974;

inline void Visible(lv_obj_t* object, bool visible) {
    if (visible) lv_obj_remove_flag(object, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}

inline lv_obj_t* Surface(lv_obj_t* parent, int x, int y, int w, int h, unsigned color, int radius=0) {
    auto* box=lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box,x,y);
    lv_obj_set_size(box,w,h);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(box,lv_color_hex(color),0);
    lv_obj_set_style_bg_opa(box,LV_OPA_COVER,0);
    lv_obj_set_style_radius(box,radius,0);
    return box;
}

inline lv_obj_t* Label(lv_obj_t* parent, int x, int y, int width, unsigned color=Cream,
                      lv_text_align_t align=LV_TEXT_ALIGN_LEFT, const lv_font_t* font=&font_puhui_20_4) {
    auto* label=lv_label_create(parent);
    lv_obj_set_pos(label,x,y);
    lv_obj_set_width(label,width);
    lv_obj_set_style_text_font(label,font,0);
    lv_obj_set_style_text_color(label,lv_color_hex(color),0);
    lv_obj_set_style_text_align(label,align,0);
    lv_label_set_long_mode(label,LV_LABEL_LONG_DOT);
    lv_label_set_text(label,"");
    return label;
}

inline void Text(lv_obj_t* label, const char* text) {
    if (strcmp(lv_label_get_text(label),text)) lv_label_set_text(label,text);
}
}

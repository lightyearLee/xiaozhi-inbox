#include "forest_ota_ui.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <esp_app_desc.h>

LV_FONT_DECLARE(font_puhui_20_4);

namespace {
constexpr auto Cream = 0xfff4d6, Mint = 0x54e2b9, Sky = 0xa6d8f4, Gold = 0xffcb72;
constexpr auto Night = 0x09213a;

lv_obj_t* Text(lv_obj_t* parent, int y, const lv_font_t* font, unsigned color) {
    auto* label = lv_label_create(parent);
    lv_obj_set_width(label, 224);
    lv_obj_set_pos(label, 8, y);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    return label;
}

void Label(lv_obj_t* obj, const char* text) {
    if (strcmp(lv_label_get_text(obj), text)) lv_label_set_text(obj, text);
}
} // namespace

void ForestOtaUi::Build(lv_obj_t* parent) {
    root_ = lv_obj_create(parent);
    lv_obj_remove_style_all(root_);
    lv_obj_set_size(root_, 240, 240);
    lv_obj_set_style_bg_color(root_, lv_color_hex(Night), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
    Label(Text(root_, 7, &font_puhui_20_4, Cream), "固件更新");

    static const lv_point_precise_t plane[] = {{0,22},{69,0},{52,49},{31,33},{21,44},{19,30},{69,0},{31,33},{19,30},{0,22}};
    line_ = lv_line_create(root_);
    lv_obj_set_pos(line_, 86, 38);
    lv_line_set_points(line_, plane, sizeof(plane) / sizeof(plane[0]));
    lv_obj_set_style_line_color(line_, lv_color_hex(Mint), 0);
    lv_obj_set_style_line_width(line_, 2, 0);
    lv_obj_set_style_line_rounded(line_, true, 0);

    phase_ = Text(root_, 93, &font_puhui_20_4, Gold);
    value_ = Text(root_, 117, &lv_font_montserrat_48, Cream);
    bar_ = lv_bar_create(root_);
    lv_obj_set_size(bar_, 192, 9);
    lv_obj_set_pos(bar_, 24, 176);
    lv_obj_set_style_bg_color(bar_, lv_color_hex(0x1d445a), LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar_, lv_color_hex(Mint), LV_PART_INDICATOR);
    origin_ = Text(root_, 190, &lv_font_montserrat_14, Sky);
    hint_ = Text(root_, 214, &font_puhui_20_4, Cream);
    Hide();
}

void ForestOtaUi::Show(const DesktopOta::Status& status) {
    using DesktopOta::Phase;
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
    // Legacy manifests can report a second line. Keep the primary status on one line.
    const auto message = status.message.substr(0, status.message.find('\n'));
    Label(phase_, message.c_str());

    const bool progress = status.total != 0;
    const auto percent = progress ? std::min<size_t>(100, 100 * status.done / status.total) : 0;
    char data[80]{};
    if (progress) {
        snprintf(data, sizeof(data), "%u%%", unsigned(percent));
        lv_obj_set_style_text_font(value_, &lv_font_montserrat_48, 0);
    } else {
        const auto* version = status.target.empty() ? esp_app_get_description()->version : status.target.c_str();
        snprintf(data, sizeof(data), "%s", version);
        lv_obj_set_style_text_font(value_, &lv_font_montserrat_20, 0);
    }
    Label(value_, data);
    if (progress) {
        lv_obj_remove_flag(bar_, LV_OBJ_FLAG_HIDDEN);
        lv_bar_set_value(bar_, percent, LV_ANIM_OFF);
    } else {
        lv_obj_add_flag(bar_, LV_OBJ_FLAG_HIDDEN);
    }

    if (status.rate)
        snprintf(data, sizeof(data), "%s   %u KiB/s", status.source.c_str(), unsigned(status.rate / 1024));
    else if (!status.source.empty())
        snprintf(data, sizeof(data), "%s", status.source.c_str());
    else if (status.phase == Phase::Ready)
        snprintf(data, sizeof(data), "%s", esp_app_get_description()->version);
    else data[0] = 0;
    Label(origin_, data);
    Label(hint_, status.busy ? (DesktopOta::Installing() ? "请保持供电" : "请稍等") :
          status.phase == Phase::Paused ? "按 BOOT 重试" :
          status.ready ? "按 BOOT 安装" : "按 BOOT 检查");
}

void ForestOtaUi::Hide() {
    lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
}

#pragma once
#include "lvgl.h"
#include <array>
#include <ctime>
#include <string>

struct DeskForecast {
    std::string day, temperature, range, observation, wind;
    std::string next_day, next_sky, next_range;
    int code = -1, next_code = -1, aqi = -1;
    time_t updated = 0, next_updated = 0, air_updated = 0;
};

class ForestClock {
public:
    void Build(lv_obj_t* parent);
    lv_obj_t* WifiIcon() const { return wifi_; }
    void Show(const tm& date, bool synced, time_t now, const DeskForecast& weather,
              bool calendar, int battery, bool charging, const std::string& reminder={});
    void Hide();
    bool AttachDialogue(lv_obj_t* container);
    void Dialogue(time_t now);

private:
    lv_obj_t *root_, *scene_, *wifi_, *heading_, *moon_, *clock_, *month_, *time_;
    lv_obj_t *case_, *tip_, *fill_, *level_, *inverse_, *bolt_;
    lv_obj_t *stamp_, *reminder_, *air_, *wind_, *month_hint_;
    std::array<lv_obj_t*,2> conditions_{}, icons_{}, ranges_{};
    std::array<lv_obj_t*,42> dates_{}, marks_{};
    lv_image_dsc_t landscape_{};
    lv_obj_t* dialogue_ = nullptr;
    time_t dialogue_minute_ = -1;
    std::array<lv_image_dsc_t,8> sprites_{};
    int theme_ = -1, last_level_ = -2, date_key_ = -2, minute_ = -1;
    bool last_charge_ = false, calendar_ = false;
    time_t weather_stamp_ = -1, next_stamp_ = -1, air_stamp_ = -1;
    uint32_t month_since_ = 0;
    int phase_ = -1;
    void Background(int theme);
    void Battery(int percent, bool charging);
    void Calendar(const tm& date);
    void Weather(const tm& date, time_t now, const DeskForecast& weather);
};

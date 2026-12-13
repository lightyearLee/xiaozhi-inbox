#include "lvgl.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <array>
#include <ctime>
#include <string>
#define private public
#include "forest_clock.h"
#undef private
uint8_t assets[4*(512+240*240)+8*24*24*4] asm("_desktop_pixels");
static uint16_t frame[240*240];
void Flush(lv_display_t* d,const lv_area_t* area,uint8_t* src) {
    for (int y=area->y1;y<=area->y2;++y) {
        const auto count=2*(area->x2-area->x1+1);
        memcpy(frame+240*y+area->x1,src,count);
        src+=count;
    }
    lv_display_flush_ready(d);
}
int main(int argc, char** argv){
    assert(argc==2);
    auto* f=fopen(argv[1],"rb");
    assert(f && fread(assets,1,sizeof(assets),f)==sizeof(assets));fclose(f);
    lv_init();
    auto* disp=lv_display_create(240,240);
    static uint16_t block[240*24];
    lv_display_set_color_format(disp,LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp,block,nullptr,sizeof(block),LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp,Flush);
    ForestClock view;
    view.Build(lv_screen_active());
    tm t{}; t.tm_year=126;t.tm_mon=11;t.tm_mday=13;t.tm_hour=15;t.tm_min=30;time_t now=mktime(&t);
    DeskForecast w{"2026-12-13","3°","-10~3°","15:00","西北风3级","2026-12-14","晴","-8~4°",1,0,123,now,now,now};
    int worst=0;
    for(int a=-1;a<=1000;a++)for(int old=0;old<2;old++){
        w.aqi=a;w.air_updated=now-(old?5500:0);
        view.Show(t,true,now,w,false,80,false);
        const char* text=lv_label_get_text(view.air_);
        auto font=lv_obj_get_style_text_font(view.air_,0);
        auto width=lv_text_get_width(text,strlen(text),font,lv_obj_get_style_text_letter_space(view.air_,0));
        worst=std::max(worst,(int)width);
        assert(font==&lv_font_montserrat_20 && width<=116);
        if((a==123&&!old)||(a==888&&old)||a==-1) {
            lv_tick_inc(200);lv_refr_now(disp);
            assert(lv_obj_get_y2(view.air_)<222 && lv_obj_get_x2(view.air_)<lv_obj_get_x(view.wind_));
            printf("%s %d\n",text,width);

        }
    }
    printf("2004 AQI cases passed, widest %d px\n",worst);
}

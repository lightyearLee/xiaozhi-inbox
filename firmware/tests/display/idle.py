"""Exercise production Muse and upstream label methods on a host LVGL 9 build.
Arguments: prepared upstream root, host folder with lv.a, lvgl/, fonts/, lv_conf.h.
On macOS, pass a third argument to test an older board overlay.
"""
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile

main=Path(sys.argv[1]).resolve()/'main'
host=Path(sys.argv[2]).resolve()
board=Path(sys.argv[3]).resolve() if len(sys.argv)>3 else main/'boards/coolkit-xz-02'
with tempfile.TemporaryDirectory() as work:
    wd=Path(work)
    (wd/'display').mkdir()
    code=(main/'display/lcd_display.cc').read_text()
    methods=code[code.index('void LcdDisplay::SetEmotion('):code.index('void LcdDisplay::SetTheme(')]
    (wd/'display/lcd_display.h').write_text(r'''
#pragma once
#include "lvgl.h"
#include "font_awesome_symbols.h"
#include <algorithm>
#include <string_view>
#include <vector>
LV_FONT_DECLARE(font_awesome_30_4);
struct DisplayLockGuard { explicit DisplayLockGuard(void*) {} };
struct LcdDisplay {
    struct { const lv_font_t* emoji_font=nullptr; } fonts_;
    int width_=240;
    lv_obj_t* container_=lv_obj_create(lv_screen_active());
    lv_obj_t* status_bar_=lv_obj_create(container_);
    lv_obj_t* content_=lv_obj_create(container_);
    lv_obj_t* emotion_label_=lv_label_create(content_);
    lv_obj_t* preview_image_=lv_image_create(content_);
    lv_obj_t* chat_message_label_=lv_label_create(content_);
    LcdDisplay(){
        lv_obj_set_size(container_,240,240);
        lv_obj_set_size(status_bar_,240,22);
        lv_obj_set_y(content_,22);
        lv_obj_set_size(content_,240,218);
        lv_obj_set_flex_flow(content_,LV_FLEX_FLOW_COLUMN);
        lv_obj_set_width(chat_message_label_,216);
        lv_obj_set_style_text_font(emotion_label_,&font_awesome_30_4,0);
    }
    virtual void SetEmotion(const char*);
    virtual void SetIcon(const char*);
    virtual void SetPreviewImage(const lv_img_dsc_t*) {}
    virtual void SetChatMessage(const char*,const char* x) {lv_label_set_text(chat_message_label_,x);}
};
using SpiLcdDisplay=LcdDisplay;
''')
    (wd/'application.h').write_text(r'''
#pragma once
enum DeviceState { kDeviceStateUnknown,kDeviceStateConnecting,kDeviceStateListening,kDeviceStateSpeaking,kDeviceStateIdle };
struct Application {
    DeviceState state=kDeviceStateUnknown;
    static Application& GetInstance() { static Application s; return s; }
    DeviceState GetDeviceState() {return state;}
};
''')
    (wd/'idle.cc').write_text('''#include "muse_display.h"
#include "application.h"
#include "forest_clock.h"
#include <cstdio>
#include <cassert>
''' + methods + r'''
uint8_t landscapes[250880] asm("_desktop_pixels");
uint8_t muse[345600] asm("_binary_muse_faces_bgra_start");
int main(){
    auto *f=fopen("muse_faces.bgra","rb");
    assert(f && fread(muse,1,sizeof(muse),f)==sizeof(muse));
    fclose(f);
    f=fopen("forest_clock.bin","rb");
    assert(f && fread(landscapes,1,sizeof(landscapes),f)==sizeof(landscapes));
    fclose(f);
    lv_init();
    auto* disp=lv_display_create(240,240);
    static uint16_t chunk[240*20];
    lv_display_set_color_format(disp,LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp,chunk,nullptr,sizeof(chunk),LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp,[](lv_display_t* d,const lv_area_t*,uint8_t*){lv_display_flush_ready(d);});
    MuseDisplay view;
    ForestClock clock;
    clock.Build(lv_screen_active());
    view.AttachForest(clock);
    auto step=[&](DeviceState state,const char* text) {
        Application::GetInstance().state=state;
        view.SetEmotion(text);
        if (!lv_obj_get_style_text_font(view.emotion_label_,0)) {
            fprintf(stderr,"FAIL null font before LVGL layout, state %s\n",text);
            exit(2);
        }
        lv_tick_inc(250);
        lv_timer_handler();
        lv_obj_update_layout(lv_screen_active());
        lv_refr_now(disp);
    };
    step(kDeviceStateUnknown,"boot");
    step(kDeviceStateIdle,"neutral");
    step(kDeviceStateUnknown,"error");
    step(kDeviceStateIdle,"neutral");
    for(int i=0;i<200;++i) {
        lv_display_set_rotation(disp,static_cast<lv_display_rotation_t>(i%4));
        step(kDeviceStateConnecting,"connecting");
        step(kDeviceStateListening,"listening");
        view.SetChatMessage("user","hello");
        step(kDeviceStateListening,"thinking");
        step(kDeviceStateSpeaking,"speaking");
        view.SetChatMessage("assistant","hi");
        step(kDeviceStateIdle,"neutral");
    }
    puts("PASS boot, idle, error, and 200 voice/idle cycles with LVGL layout and redraw");
}
''')
    flags=['-I'+str(p) for p in (wd,board,host,host/'lvgl',host/'fonts/include')]+['-DLV_CONF_INCLUDE_SIMPLE']
    sp.run([os.environ.get('CC','cc'),'-std=gnu11',*flags,'-c',host/'fonts/src/font_awesome_30_4.c','-o',wd/'icons.o'],check=True)
    sp.run([os.environ.get('CC','cc'),'-std=gnu11',*flags,'-c',board/'clock_digits.c','-o',wd/'digits.o'],check=True)
    sp.run([os.environ.get('CXX','c++'),'-std=c++17',*flags,wd/'idle.cc',board/'muse_display.cc',
            board/'forest_clock.cc',wd/'digits.o',wd/'icons.o',host/'lv.a','-o',wd/'idle'],check=True)
    sys.exit(sp.run([wd/'idle'],cwd=board).returncode)

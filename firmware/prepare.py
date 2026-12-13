"""Apply the desktop overlay to a fresh copy of the pinned Xiaozhi 1.7.4 source."""
from pathlib import Path
from forest_art import generate
from prepare_network import prepare_components, prepare_voice
import shutil
import sys

root = Path(sys.argv[1]).resolve()
src = Path(__file__).resolve().parent
board = root / 'main/boards/coolkit-xz-02'
board.mkdir(exist_ok=False)
for name in ['config.h', 'power_manager.h']:
    shutil.copy(root / 'main/boards/xingzhi-cube-1.54tft-wifi' / name, board / name)
generate(board / 'forest_clock.bin')
for name in ['forest_clock.cc', 'forest_clock.h', 'forest_theme.h', 'inbox_model.h',
             'forest_inbox_ui.cc', 'forest_inbox_ui.h', 'forest_reminder_ui.cc', 'forest_reminder_ui.h',
             'system_overlay.cc', 'system_overlay.h', 'network_notice.h', 'forest_ota_ui.cc', 'forest_ota_ui.h', 'ota_range.h', 'coolkit.cc', 'desktop.h', 'desktop.cc', 'reminder_tools.cc', 'clock_digits.c',
             'lunar_date.h', 'calendar_events.h', 'solar_term_dates.h', 'boot_trial.h', 'desktop_ota.h', 'desktop_ota.cc', 'ota_public.pem', 'radio_policy.h', 'story_radio.h', 'story_radio.cc', 'minimp3.h', 'muse_display.h', 'muse_display.cc', 'muse_faces.bgra', 'forest_radio_ui.cc', 'forest_radio_ui.h', 'forest_story.rgb565']:
    shutil.copy(src / name, board / name)

for asset in ['desk_alarm.p3', 'desk_message.p3']:
    shutil.copy(src / asset, root / 'main/assets/common' / asset)

def replace(path, old, new):
    target = root / path
    text = target.read_text()
    if text.count(old) != 1:
        raise ValueError(f'Unexpected upstream content: {path}')
    target.write_text(text.replace(old, new))

# Publish a valid percentage only after the existing ADC sample window fills.
power_manager = 'main/boards/coolkit-xz-02/power_manager.h'
replace(power_manager, '#include <vector>', '#include <atomic>\n#include <vector>')
replace(power_manager, '    uint32_t battery_level_ = 0;',
        '    std::atomic<int> battery_level_{-1};')
replace(power_manager, '    bool is_charging_ = false;',
        '    std::atomic<bool> is_charging_{false};')
replace(power_manager, '        ESP_ERROR_CHECK(adc_oneshot_read(adc_handle_, ADC_CHANNEL_6, &adc_value));',
        '''        const auto err = adc_oneshot_read(adc_handle_, ADC_CHANNEL_6, &adc_value);
        if (err != ESP_OK) {
            adc_values_.clear();
            battery_level_.store(-1);
            return; // Retry during the next battery tick.
        }
        int level = 0;''')
replace(power_manager, '            battery_level_ = 0;', '            level = 0;')
replace(power_manager, '            battery_level_ = 100;', '            level = 100;')
replace(power_manager, '                battery_level_ = levels[i].level + ratio * (levels[i+1].level - levels[i].level);',
        '                level = levels[i].level + ratio * (levels[i+1].level - levels[i].level);')
replace(power_manager, '            bool new_low_battery_status = battery_level_ <= kLowBatteryLevel;',
        '            battery_level_.store(level);\n            bool new_low_battery_status = level <= kLowBatteryLevel;')
replace(power_manager, 'average: %ld level: %ld", adc_value, average_adc, battery_level_',
        'average: %ld level: %d", adc_value, average_adc, battery_level_.load()')
replace(power_manager, '    uint8_t GetBatteryLevel() {\n        return battery_level_;',
        '    int GetBatteryLevel() {\n        return battery_level_.load();')

replace('main/Kconfig.projbuild', '    config BOARD_TYPE_BREAD_COMPACT_WIFI\n',
        '    config BOARD_TYPE_COOLKIT_DESKTOP\n        bool "CoolKit XZ-02 Desktop"\n        depends on IDF_TARGET_ESP32S3\n    config BOARD_TYPE_BREAD_COMPACT_WIFI\n')
replace('main/CMakeLists.txt', 'if(CONFIG_BOARD_TYPE_BREAD_COMPACT_WIFI)\n',
        'if(CONFIG_BOARD_TYPE_COOLKIT_DESKTOP)\n    set(BOARD_TYPE "coolkit-xz-02")\nelseif(CONFIG_BOARD_TYPE_BREAD_COMPACT_WIFI)\n')
with (root / 'main/CMakeLists.txt').open('a') as f:
    f.write('\nif(CONFIG_BOARD_TYPE_COOLKIT_DESKTOP)\n'
            '    target_add_binary_data(${COMPONENT_LIB} "boards/coolkit-xz-02/muse_faces.bgra" BINARY)\n'
            '    target_add_binary_data(${COMPONENT_LIB} "boards/coolkit-xz-02/ota_public.pem" TEXT)\n'
            '    target_add_binary_data(${COMPONENT_LIB} "boards/coolkit-xz-02/forest_clock.bin" BINARY)\n'
            '    target_add_binary_data(${COMPONENT_LIB} "boards/coolkit-xz-02/forest_story.rgb565" BINARY)\n'
            'endif()\n')
replace('main/idf_component.yml', '  espressif/esp_codec_dev:', '  espressif/esp_audio_codec: ==2.6.2\n  espressif/esp_codec_dev:')
replace('CMakeLists.txt', 'set(PROJECT_VER "1.7.4")', 'set(PROJECT_VER "1.7.4-desktop.31")')
# Official activation and conversation provisioning continue; a stock OTA would replace this UI.
app = root / 'main/application.cc'
text = app.read_text()
start = text.index('        if (ota_.HasNewVersion()) {')
end = text.index('        ota_.MarkCurrentVersionValid();', start)
app.write_text(text[:start] + text[end:])

# Reuse the status bar's readings for both desktop screens.
replace('main/display/display.h', '    virtual void UpdateStatusBar(bool update_all = false);', """    virtual void UpdateStatusBar(bool update_all = false);
    // Called with the display locked. The labels live for the lifetime of the screen.
    void MirrorStatusIcons(lv_obj_t* network, lv_obj_t* battery, bool radio = false);""")
replace('main/display/display.h', '    bool muted_ = false;', """    lv_obj_t* network_mirrors_[2]{};
    lv_obj_t* battery_mirrors_[2]{};
    bool muted_ = false;""")
replace('main/display/display.cc', 'void Display::UpdateStatusBar(bool update_all) {', """void Display::MirrorStatusIcons(lv_obj_t* network, lv_obj_t* battery, bool radio) {
    network_mirrors_[radio] = network;
    battery_mirrors_[radio] = battery;
    if (network_icon_) lv_label_set_text(network, network_icon_);
    if (battery && battery_icon_) lv_label_set_text(battery, battery_icon_);
}

void Display::UpdateStatusBar(bool update_all) {""")
replace('main/display/display.cc', '            lv_label_set_text(battery_label_, battery_icon_);',
        '            lv_label_set_text(battery_label_, battery_icon_);\n'
        '            for (auto* icon : battery_mirrors_) if (icon) lv_label_set_text(icon, battery_icon_);')
replace('main/display/display.cc', '                lv_label_set_text(network_label_, network_icon_);',
        '                lv_label_set_text(network_label_, network_icon_);\n'
        '                for (auto* icon : network_mirrors_) if (icon) lv_label_set_text(icon, network_icon_);')

# Use local conversation events even when the server sends no emotion.
replace('main/application.cc', '                    display->SetChatMessage("user", message.c_str());',
        '                    display->SetChatMessage("user", message.c_str());\n'
        '                    if (device_state_ == kDeviceStateListening) display->SetEmotion("thinking");')
for status in ('CONNECTING', 'LISTENING'):
    replace('main/application.cc',
            f'            display->SetStatus(Lang::Strings::{status});\n            display->SetEmotion("neutral");',
            f'            display->SetStatus(Lang::Strings::{status});\n            display->SetEmotion("{status.lower()}");')
replace('main/application.cc', '            display->SetStatus(Lang::Strings::SPEAKING);',
        '            display->SetStatus(Lang::Strings::SPEAKING);\n            display->SetEmotion("speaking");')
# Use UTC system time for TLS, Beijing time for localtime() and for the upstream status bar.
ota = root / 'main/ota.cc'
text = ota.read_text()
start = text.index('            if (cJSON_IsNumber(timezone_offset))')
end = text.index('}',start)+1
ota.write_text((text[:start]+text[end:]).replace('        cJSON *timezone_offset = cJSON_GetObjectItem(server_time, "timezone_offset");',''))
with (root / 'sdkconfig.defaults.esp32s3').open('a') as f:
    f.write('\nCONFIG_BOARD_TYPE_COOLKIT_DESKTOP=y\nCONFIG_PM_ENABLE=y\nCONFIG_LV_FONT_MONTSERRAT_48=y\nCONFIG_LV_FONT_MONTSERRAT_20=y\nCONFIG_LV_FONT_MONTSERRAT_28=y\nCONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y\n')
    # Permit the international stream to keep more than four TCP segments in flight.
    f.write('CONFIG_LWIP_TCP_WND_DEFAULT=28800\nCONFIG_LWIP_TCP_RECVMBOX_SIZE=24\n')
with (root / 'partitions/v1/16m.csv').open('a') as f:
    f.write('\ndeskstore, data, nvs, 0xd00000, 0x300000,\n')

# Carry the reminder volume on its own packets so speech and the saved volume are unaffected.
replace('main/protocols/protocol.h', '    int frame_duration = 0;', '    int frame_duration = 0;\n    int reminder_floor = 0;')
replace('main/application.h', '    void PlaySound(const std::string_view& sound);',
        '    void PlayReminderSound(const std::string_view& sound, int volume_floor);\n    void PlaySound(const std::string_view& sound, int reminder_floor = 0);')
replace('main/application.cc', 'void Application::PlaySound(const std::string_view& sound) {', """void Application::PlayReminderSound(const std::string_view& sound, int volume_floor) {
    aborted_ = false;
    ResetDecoder();
    PlaySound(sound, volume_floor);
}

void Application::PlaySound(const std::string_view& sound, int reminder_floor) {""")
replace('main/application.cc', '        packet.payload.resize(payload_size);',
        '        packet.reminder_floor = reminder_floor;\n        packet.payload.resize(payload_size);')
replace('main/application.cc', '        codec->OutputData(pcm);', """        if (packet.reminder_floor > 0) {
            codec->OutputReminderData(pcm, packet.reminder_floor);
        } else {
            codec->OutputData(pcm);
        }""")
replace('main/audio_codecs/audio_codec.h', '    virtual bool InputData',
        '    virtual void OutputReminderData(std::vector<int16_t>& data, int) { OutputData(data); }\n    virtual bool InputData')
replace('main/audio_codecs/no_audio_codec.h', '    virtual ~NoAudioCodec();',
        '    void OutputReminderData(std::vector<int16_t>& data, int floor) override;\n    virtual ~NoAudioCodec();\nprivate:\n    int WriteAtVolume(const int16_t* data, int samples, int volume);')
replace('main/audio_codecs/no_audio_codec.cc', 'int NoAudioCodec::Write(const int16_t* data, int samples) {', """void NoAudioCodec::OutputReminderData(std::vector<int16_t>& data, int floor) {
    const int volume = output_volume_;
    WriteAtVolume(data.data(), data.size(), volume > 0 && volume < floor ? floor : volume);
}

int NoAudioCodec::Write(const int16_t* data, int samples) {
    return WriteAtVolume(data, samples, output_volume_);
}

int NoAudioCodec::WriteAtVolume(const int16_t* data, int samples, int volume) {""")
replace('main/audio_codecs/no_audio_codec.cc', 'pow(double(output_volume_) / 100.0', 'pow(double(volume) / 100.0')

# Share one speaker between priority speech/alerts and the live radio.
replace('main/application.cc', '#include "application.h"', '#include "application.h"\n#include "boards/coolkit-xz-02/story_radio.h"')
replace('main/application.cc', """        if (packet.reminder_floor > 0) {
            codec->OutputReminderData(pcm, packet.reminder_floor);
        } else {
            codec->OutputData(pcm);
        }""", '        StoryRadio::OutputForeground(codec, pcm, packet.reminder_floor);')
replace('main/application.cc', '                        if (listening_mode_ == kListeningModeManualStop) {',
        """                        if (StoryRadio::TakeVoiceHandoff()) {
                            protocol_->CloseAudioChannel();
                        } else if (listening_mode_ == kListeningModeManualStop) {""")

# Confirm a trial OTA boot only after the application has initialized audio and connected its protocol.
ota_header = '#include "boards/coolkit-xz-02/desktop_ota.h"'
replace('main/main.cc', '#include "application.h"', '#include "application.h"\n' + ota_header)
replace('main/main.cc', '    Application::GetInstance().Start();',
        '    DesktopOta::StartBootCheck();\n    Application::GetInstance().Start();')
replace('main/application.cc', '#include "application.h"', '#include "application.h"\n' + ota_header)
replace('main/application.cc', '        ota_.MarkCurrentVersionValid();\n', '')
replace('main/application.cc', '    if (protocol_started) {\n',
        '    if (protocol_started) {\n        DesktopOta::ProtocolReady();\n')
replace('main/application.cc', '        Schedule([this, &wake_word]() {',
        """        Schedule([this, &wake_word]() {
            if (DesktopOta::Installing()) {
                wake_word_->StartDetection();
                return;
            }""")

prepare_components(root, src, replace)
prepare_voice(replace)


# Reject queued UI events left over from a completed conversation.
replace('main/application.h', '#include <mutex>', '#include <atomic>\n#include <mutex>')
replace('main/application.h', '    volatile DeviceState device_state_', 
        '    std::atomic<unsigned> conversation_epoch_{0};\n    volatile DeviceState device_state_')
replace('main/application.cc', '    device_state_ = state;',
        '    if (state==kDeviceStateIdle || state==kDeviceStateConnecting) ++conversation_epoch_;\n    device_state_ = state;')
for prefix,check in [
        ('Schedule([this, display, message = std::string(text->valuestring)]() {',
         'Schedule([this, display, epoch=conversation_epoch_.load(), message = std::string(text->valuestring)]() {'),
        ('Schedule([this, display, emotion_str = std::string(emotion->valuestring)]() {',
         'Schedule([this, display, epoch=conversation_epoch_.load(), emotion_str = std::string(emotion->valuestring)]() {')]:
    target = root / 'main/application.cc'
    data = target.read_text()
    if data.count(prefix) != (2 if 'message =' in prefix else 1):
        raise ValueError('Unexpected incoming dialogue callbacks')
    data = data.replace(prefix, check+'\n                    if (epoch!=conversation_epoch_) return;')
    target.write_text(data)

# Use a single continuous surface for the non-WeChat conversation view.
lcd = "main/display/lcd_display.cc"
for theme in ("DARK_THEME", "LIGHT_THEME"):
    kind = theme.split("_")[0]
    for key, field, color in (("background","BACKGROUND","0x09213a"),
                              ("text","TEXT","0xfff4d6"),
                              ("chat_background","CHAT_BACKGROUND","0x09213a"),
                              ("border","BORDER","0x09213a")):
        replace(lcd, f"    .{key} = {kind}_{field}_COLOR,", f"    .{key} = lv_color_hex({color}),")
replace(lcd, "    lv_obj_set_style_pad_all(content_, 5, 0);",
        "    lv_obj_set_style_pad_all(content_, 5, 0);\n    lv_obj_set_style_border_width(content_, 0, 0);")

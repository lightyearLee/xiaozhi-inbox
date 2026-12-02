"""Apply the desktop overlay to a fresh copy of the pinned Xiaozhi 1.7.4 source."""
from pathlib import Path
import shutil
import sys

root = Path(sys.argv[1]).resolve()
src = Path(__file__).resolve().parent
board = root / 'main/boards/coolkit-xz-02'
board.mkdir(exist_ok=False)
for name in ['config.h', 'power_manager.h']:
    shutil.copy(root / 'main/boards/xingzhi-cube-1.54tft-wifi' / name, board / name)
for name in ['coolkit.cc', 'desktop.h', 'desktop.cc', 'reminder_tools.cc', 'clock_digits.c', 'lunar_date.h']:
    shutil.copy(src / name, board / name)

for asset in ['desk_alarm.p3', 'desk_message.p3']:
    shutil.copy(src / asset, root / 'main/assets/common' / asset)

def replace(path, old, new):
    target = root / path
    text = target.read_text()
    if text.count(old) != 1:
        raise ValueError(f'Unexpected upstream content: {path}')
    target.write_text(text.replace(old, new))

replace('main/Kconfig.projbuild', '    config BOARD_TYPE_BREAD_COMPACT_WIFI\n',
        '    config BOARD_TYPE_COOLKIT_DESKTOP\n        bool "CoolKit XZ-02 Desktop"\n        depends on IDF_TARGET_ESP32S3\n    config BOARD_TYPE_BREAD_COMPACT_WIFI\n')
replace('main/CMakeLists.txt', 'if(CONFIG_BOARD_TYPE_BREAD_COMPACT_WIFI)\n',
        'if(CONFIG_BOARD_TYPE_COOLKIT_DESKTOP)\n    set(BOARD_TYPE "coolkit-xz-02")\nelseif(CONFIG_BOARD_TYPE_BREAD_COMPACT_WIFI)\n')
replace('CMakeLists.txt', 'set(PROJECT_VER "1.7.4")', 'set(PROJECT_VER "1.7.4-desktop.6")')
# Official activation and conversation provisioning continue; a stock OTA would replace this UI.
app = root / 'main/application.cc'
text = app.read_text()
start = text.index('        if (ota_.HasNewVersion()) {')
end = text.index('        ota_.MarkCurrentVersionValid();', start)
app.write_text(text[:start] + text[end:])
# Use UTC system time for TLS, Beijing time for localtime() and for the upstream status bar.
ota = root / 'main/ota.cc'
text = ota.read_text()
start = text.index('            if (cJSON_IsNumber(timezone_offset))')
end = text.index('}',start)+1
ota.write_text((text[:start]+text[end:]).replace('        cJSON *timezone_offset = cJSON_GetObjectItem(server_time, "timezone_offset");',''))
with (root / 'sdkconfig.defaults.esp32s3').open('a') as f:
    f.write('\nCONFIG_BOARD_TYPE_COOLKIT_DESKTOP=y\nCONFIG_LV_FONT_MONTSERRAT_48=y\nCONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y\n')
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

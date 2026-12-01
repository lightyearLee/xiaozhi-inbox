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
for name in ['coolkit.cc', 'desktop.h', 'desktop.cc', 'reminder_tools.cc']:
    shutil.copy(src / name, board / name)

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
replace('CMakeLists.txt', 'set(PROJECT_VER "1.7.4")', 'set(PROJECT_VER "1.7.4-desktop.3")')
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

# Local reminders can play after the idle audio loop has powered the speaker down.
replace('main/application.h', '    void PlaySound(', '    void PlayReminderSound(const std::string_view& sound);\n    void PlaySound(')
replace('main/application.cc', 'void Application::PlaySound(', """void Application::PlayReminderSound(const std::string_view& sound) {
    aborted_ = false;
    ResetDecoder();
    PlaySound(sound);
}

void Application::PlaySound(""")

"""Install the pinned network components and add the desktop connection paths."""
from hashlib import sha256
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory
from zipfile import ZipFile
from io import BytesIO
import os

COMPONENTS = (
    ("esp-wifi-connect", "2.4.3", "a9d2174d1c96ca0f3a93d869a4395e8a537c60892f7a452b8f46df879b4f4dca", "wifi25.patch", "~2.4.2"),
    ("esp-ml307", "2.1.6", "ce8fa9d8a95e329ad21a0ad6e3b30c32f0ad37a91df44cfc5592e5ec675d3c9e", "transport25.patch", "~2.1.5"),
)


def prepare_components(root, source, replace):
    with TemporaryDirectory() as temp:
        for name, version, digest, patch, upstream_version in COMPONENTS:
            archive = f"78__{name}-v{version}.zip"
            if cache := os.environ.get("DESKTOP25_COMPONENT_ARCHIVES"):
                data = (Path(cache) / archive).read_bytes()
            else:
                downloaded = Path(temp) / archive
                url = f"https://components-file.espressif.com/components/78/{name}/{version}/{archive}"
                run(["curl", "--fail", "--silent", "--show-error", "--location",
                     "--retry", "2", "--connect-timeout", "10", "--max-time", "75",
                     "--output", str(downloaded), url], check=True)
                data = downloaded.read_bytes()
            if sha256(data).hexdigest() != digest:
                raise ValueError(f"Unexpected component archive: {name} {version}")
            component = root / "components" / f"78__{name}"
            component.mkdir(parents=True, exist_ok=False)
            with ZipFile(BytesIO(data)) as zip_file:
                zip_file.extractall(component)
            with (source / patch).open("rb") as diff:
                run(["patch", "--batch", "--fuzz=0", "-p1"], cwd=component, stdin=diff, check=True)
            replace("main/idf_component.yml", f"  78/{name}: {upstream_version}\n",
                    f'  78/{name}:\n    version: "=={version}"\n    override_path: ../components/78__{name}\n')


def prepare_voice(replace):
    app = "main/application.cc"
    replace(app, '#include "application.h"', '#include "application.h"\n#include <wifi_station.h>\n#include "boards/coolkit-xz-02/network_notice.h"')
    replace("main/application.h", "    void OnClockTimer();", """    void OnClockTimer();
    bool OpenDesktopVoiceChannel();
    void RecoverDesktopVoice(const char* notice);""")
    # Keep the application task as the sole owner of protocol open and close.
    replace(app, "void Application::ToggleChatState() {", """void Application::RecoverDesktopVoice(const char* notice) {
    DeskNetworkNotice::Show(notice);
    SetDeviceState(kDeviceStateIdle);
}

bool Application::OpenDesktopVoiceChannel() {
    if (device_state_ != kDeviceStateIdle || DesktopOta::Installing()) return false;
    auto& wifi = WifiStation::GetInstance();
    auto& board = Board::GetInstance();
    const auto started = esp_timer_get_time();
    if (wifi.IsConnected() && protocol_->IsAudioChannelOpened()) return true;

    SetDeviceState(kDeviceStateConnecting);
    board.SetPowerSaveMode(false);
    if (!wifi.IsConnected()) {
        auto display = board.GetDisplay();
        wifi.RequestRecovery();
        constexpr int64_t recovery_window_us = 3000000;
        while (!wifi.IsConnected() && esp_timer_get_time() - started < recovery_window_us) {
            display->SetStatus(wifi.GetPhase() == WifiStation::Phase::Address ?
                               "正在获取地址" : "正在恢复 Wi-Fi");
            wifi.WaitForConnected(200);
        }
    }

    bool opened = false;
    if (wifi.IsConnected()) {
        board.GetDisplay()->SetStatus("正在连接助手");
        opened = protocol_->OpenAudioChannel();
        if (opened && !wifi.IsConnected()) {
            protocol_->CloseAudioChannel();
            opened = false;
        }
    }
    const auto elapsed = (esp_timer_get_time() - started) / 1000;
    ESP_LOGI(TAG, "Assistant connection result=%d elapsed_ms=%lld", opened, static_cast<long long>(elapsed));
    if (opened) {
        DesktopOta::ProtocolReady();
        return true;
    }
    board.SetPowerSaveMode(true);
    RecoverDesktopVoice(wifi.IsConnected() ? "助手暂不可用" : "Wi-Fi 未恢复");
    return false;
}

void Application::ToggleChatState() {""")
    # There are two manual entry points and one wake-word entry point.
    block = """            if (!protocol_->IsAudioChannelOpened()) {
                SetDeviceState(kDeviceStateConnecting);
                if (!protocol_->OpenAudioChannel()) {
                    return;
                }
            }"""
    for mode in ("aec_mode_ == kAecOff ? kListeningModeAutoStop : kListeningModeRealtime", "kListeningModeManualStop"):
        replace(app, block + f"\n\n            SetListeningMode({mode});",
                f"            if (!OpenDesktopVoiceChannel()) return;\n            SetListeningMode({mode});")
    replace(app, "Schedule([this, &wake_word]() {", "Schedule([this, wake_word]() {")
    replace(app, """                wake_word_->EncodeWakeWordData();

                if (!protocol_->IsAudioChannelOpened()) {
                    SetDeviceState(kDeviceStateConnecting);
                    if (!protocol_->OpenAudioChannel()) {
                        wake_word_->StartDetection();
                        return;
                    }
                }""", """                if (!OpenDesktopVoiceChannel()) {
                    wake_word_->StartDetection();
                    return;
                }
                wake_word_->EncodeWakeWordData();""")
    replace(app, """    protocol_->OnNetworkError([this](const std::string& message) {
        SetDeviceState(kDeviceStateIdle);
        Alert(Lang::Strings::ERROR, message.c_str(), "sad", Lang::Sounds::P3_EXCLAMATION);
    });""", """    protocol_->OnNetworkError([this](const std::string&) {
        Schedule([this]() {
            if ((device_state_ == kDeviceStateListening || device_state_ == kDeviceStateSpeaking) &&
                !protocol_->IsAudioChannelOpened()) {
                protocol_->CloseAudioChannel();
                RecoverDesktopVoice("助手连接已中断");
            }
        });
    });""")
    replace(app, """    protocol_->OnAudioChannelClosed([this, &board]() {
        board.SetPowerSaveMode(true);
        Schedule([this]() {
            auto display = Board::GetInstance().GetDisplay();
            display->SetChatMessage("system", "");
            SetDeviceState(kDeviceStateIdle);
        });
    });""", """    protocol_->OnAudioChannelClosed([this, &board]() {
        Schedule([this, &board]() {
            if (protocol_->IsAudioChannelOpened()) return;
            board.SetPowerSaveMode(true);
            if (device_state_ != kDeviceStateListening && device_state_ != kDeviceStateSpeaking) return;
            board.GetDisplay()->SetChatMessage("system", "");
            SetDeviceState(kDeviceStateIdle);
        });
    });""")
    replace(app, """    display->UpdateStatusBar();

    // Print""", """    display->UpdateStatusBar();
    if (!WifiStation::GetInstance().IsConnected() &&
        (device_state_ == kDeviceStateListening || device_state_ == kDeviceStateSpeaking)) {
        Schedule([this]() {
            if (WifiStation::GetInstance().IsConnected() ||
                (device_state_ != kDeviceStateListening && device_state_ != kDeviceStateSpeaking)) return;
            protocol_->CloseAudioChannel();
            RecoverDesktopVoice("Wi-Fi 已断开");
        });
    }

    // Print""")
    board = "main/boards/common/wifi_board.cc"
    replace(board, '    wifi_station.OnScanBegin([this]() {\n        auto display = Board::GetInstance().GetDisplay();\n        display->ShowNotification(Lang::Strings::SCANNING_WIFI, 30000);\n    });\n    wifi_station.OnConnect([this](const std::string& ssid) {\n        auto display = Board::GetInstance().GetDisplay();\n        std::string notification = Lang::Strings::CONNECT_TO;\n        notification += ssid;\n        notification += "...";\n        display->ShowNotification(notification.c_str(), 30000);\n    });\n    wifi_station.OnConnected([this](const std::string& ssid) {\n        auto display = Board::GetInstance().GetDisplay();\n        std::string notification = Lang::Strings::CONNECTED_TO;\n        notification += ssid;\n        display->ShowNotification(notification.c_str(), 30000);\n    });\n', "")

    replace(board, """    // Try to connect to WiFi, if failed, launch the WiFi configuration AP
    if (!wifi_station.WaitForConnected(60 * 1000)) {
        wifi_station.Stop();
        wifi_config_mode_ = true;
        EnterWifiConfigMode();
        return;
    }""", """    // Saved credentials survive a temporary outage. BOOT can still request setup.
    auto display = Board::GetInstance().GetDisplay();
    while (!wifi_station.WaitForConnected(2000)) {
        display->SetStatus(wifi_station.GetPhase() == WifiStation::Phase::Address ?
                           "正在获取地址" : "恢复 Wi-Fi，按 BOOT 配网");
    }""")
    # Clear failed attempts before the next request can consume a delayed hello.
    ws = "main/protocols/websocket_protocol.cc"
    mqtt = "main/protocols/mqtt_protocol.cc"
    for filename, ms in [(ws, 3500), (mqtt, 4000)]:
        replace(filename, "pdMS_TO_TICKS(10000)", f"pdMS_TO_TICKS({ms})")
    replace(ws, """    if (websocket_ != nullptr) {
        delete websocket_;
    }

    Settings settings""", """    CloseAudioChannel();
    xEventGroupClearBits(event_group_handle_, WEBSOCKET_PROTOCOL_SERVER_HELLO_EVENT);

    Settings settings""")
    replace(ws, """    error_occurred_ = false;

    websocket_""", """    error_occurred_ = false;
    session_id_.clear();

    websocket_""")
    for marker in ('SetError(Lang::Strings::SERVER_NOT_CONNECTED);', 'if (!SendText(message)) {', 'SetError(Lang::Strings::SERVER_TIMEOUT);'):
        # The connect and handshake failure branches are all in OpenAudioChannel.
        if marker == 'if (!SendText(message)) {':
            replace(ws, marker + "\n        return false;", marker + "\n        CloseAudioChannel();\n        return false;")
        else:
            replace(ws, marker + "\n        return false;", marker + "\n        CloseAudioChannel();\n        return false;")
    replace(mqtt, """        SetError(Lang::Strings::SERVER_NOT_CONNECTED);
        return false;""", """        delete mqtt_;
        mqtt_ = nullptr;
        SetError(Lang::Strings::SERVER_NOT_CONNECTED);
        return false;""")
    replace(mqtt, """        if (udp_ != nullptr) {
            delete udp_;
            udp_ = nullptr;
        }
    }

    std::string message""", """        if (udp_ == nullptr) return;
        delete udp_;
        udp_ = nullptr;
    }

    std::string message""")
    replace(mqtt, """    SendText(message);

    if (on_audio_channel_closed_""", """    if (mqtt_ && mqtt_->IsConnected()) SendText(message);

    if (on_audio_channel_closed_""")
    for marker in ('if (!SendText(message)) {', 'SetError(Lang::Strings::SERVER_TIMEOUT);'):
        replace(mqtt, marker + "\n        return false;", marker +
                "\n        delete mqtt_;\n        mqtt_ = nullptr;\n        return false;")
    replace(mqtt, "    udp_->Connect(udp_server_, udp_port_);", """    if (!udp_->Connect(udp_server_, udp_port_)) {
        delete udp_;
        udp_ = nullptr;
        return false;
    }""")

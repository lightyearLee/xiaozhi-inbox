#include "wifi_board.h"
#include "audio_codecs/no_audio_codec.h"
#include "display/lcd_display.h"
#include "system_reset.h"
#include "application.h"
#include "button.h"
#include "desktop.h"
#include "desktop_ota.h"
#include "story_radio.h"
#include "muse_display.h"
#include "settings.h"
#include "config.h"
#include <atomic>
#include <mutex>
#include <esp_pm.h>
#include "iot/thing_manager.h"
#include "led/single_led.h"
#include "assets/lang_config.h"
#include "power_manager.h"

#include <esp_log.h>
#include <esp_lcd_panel_vendor.h>
#include <wifi_station.h>

#include <driver/rtc_io.h>

#define TAG "CoolKitDesktop"

LV_FONT_DECLARE(font_puhui_20_4);
LV_FONT_DECLARE(font_awesome_20_4);


class CoolKitDesktop : public WifiBoard {
private:
    Button boot_button_;
    Button volume_up_button_;
    Button volume_down_button_;
    SpiLcdDisplay* display_ = nullptr;
    Desktop desktop_;
    PowerManager* power_manager_;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;

    enum class Screen { On, Dim, Off };
    Screen screen_ = Screen::On;
    std::atomic<bool> manual_standby_{false};
    std::atomic<uint32_t> last_activity_{0}, last_input_{0};
    int cpu_mhz_ = 0;
    uint32_t last_pm_error_ = 0;
    bool retry_pm_ = false;
    bool last_fast_network_ = false;
    bool wifi_save_requested_ = true;
    std::mutex wifi_pm_mutex_;

    void NoteActivity() {
        const auto now = lv_tick_get();
        last_activity_ = now;
        last_input_ = now;
    }

    void SetCpuFrequency(int mhz) {
        if (cpu_mhz_ == mhz || (retry_pm_ && lv_tick_elaps(last_pm_error_) < 1000)) return;
        esp_pm_config_t config{};
        config.max_freq_mhz = mhz;
        config.min_freq_mhz = mhz;
        config.light_sleep_enable = false;
        const esp_err_t err = esp_pm_configure(&config);
        retry_pm_ = err != ESP_OK;
        if (retry_pm_) {
            last_pm_error_ = lv_tick_get();
            ESP_LOGE(TAG, "CPU %d MHz: %s", mhz, esp_err_to_name(err));
            return;
        }
        cpu_mhz_ = mhz;
        ESP_LOGI(TAG, "CPU configured at %d MHz", mhz);
    }

    // Only the desktop's LVGL timer applies screen and CPU transitions.
    bool UpdateStandby(bool attention) {
        const bool idle = Application::GetInstance().CanEnterSleepMode();
        const bool manual = manual_standby_.load();
        const bool battery = power_manager_->IsDischarging();
        if (!idle || !battery || (manual && attention)) last_activity_ = lv_tick_get();
        const auto sleep = StoryRadio::GetSleepDisplay();
        const bool sleep_can_dim = idle && !attention && lv_tick_elaps(last_input_.load()) >= 10000;
        Screen next = Screen::On;
        if ((idle && manual && !attention) || (sleep_can_dim && sleep == StoryRadio::SleepDisplay::Off)) {
            next = Screen::Off;
        } else if ((sleep_can_dim && sleep == StoryRadio::SleepDisplay::Dim) ||
                   (idle && !manual && battery && lv_tick_elaps(last_activity_.load()) >= 60000)) {
            next = Screen::Dim;
        }
        const bool fast_network = StoryRadio::Enabled() || DesktopOta::Installing();
        if (last_fast_network_ != fast_network) {
            std::lock_guard<std::mutex> lock(wifi_pm_mutex_);
            WifiBoard::SetPowerSaveMode(wifi_save_requested_ && !fast_network);
            last_fast_network_ = fast_network;
        }
        SetCpuFrequency(next == Screen::Off && !fast_network ? 160 : CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
        if (next != screen_) {
            if (next == Screen::Off || screen_ == Screen::Off) {
                const esp_err_t err = esp_lcd_panel_disp_on_off(panel_, next != Screen::Off);
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "Panel power: %s", esp_err_to_name(err));
                    return true; // Retry the transition on the next tick.
                }
            }
            if (next == Screen::On) GetBacklight()->RestoreBrightness();
            else GetBacklight()->SetBrightness(next == Screen::Off ? 0 : 12);
            if (screen_ == Screen::Off) lv_obj_invalidate(lv_screen_active());
            screen_ = next;
            ESP_LOGI(TAG, "Screen %s", next == Screen::Off ? "off" : next == Screen::Dim ? "dim" : "on");
        }
        return next != Screen::Off;
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_SDA;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_SCL;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    unsigned rotation_ = 0;

    void ApplyRotation(unsigned turns) {
        DisplayLockGuard guard(display_);
        // LVGL expresses rotation of the physical display. Rotate the content clockwise.
        static constexpr lv_display_rotation_t directions[] = {
            LV_DISPLAY_ROTATION_0, LV_DISPLAY_ROTATION_270,
            LV_DISPLAY_ROTATION_180, LV_DISPLAY_ROTATION_90
        };
        // The square glass occupies the first 240 rows of the ST7789's 320-row RAM.
        // Mirroring the long axis moves the visible window by 80 pixels.
        lv_display_set_rotation(lv_display_get_default(), directions[turns]);
        ESP_ERROR_CHECK(esp_lcd_panel_set_gap(panel_, turns == 3 ? 80 : 0, turns == 2 ? 80 : 0));
        lv_obj_invalidate(lv_screen_active());
        rotation_ = turns;
    }

    void InitializeButtons() {
        boot_button_.OnLongPress([this]() {
            if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) return;
            NoteActivity();
            if (desktop_.Press(DeskKey::BootLong)) return;
            if (!StoryRadio::SetEnabled(!StoryRadio::Enabled()))
                SystemOverlay::Post(SystemOverlay::Kind::Failure,0,"电台启动失败");
        });
        boot_button_.OnMultipleClick([this]() {
            if (DesktopOta::Installing()) return;
            NoteActivity();
            const bool enabled = !manual_standby_.load();
            manual_standby_.store(enabled);
            SystemOverlay::Post(SystemOverlay::Kind::Standby,enabled);
            ESP_LOGI(TAG, "Manual standby %s", enabled ? "enabled" : "disabled");
        }, 3);
        boot_button_.OnDoubleClick([this]() {
            Application::GetInstance().Schedule([this]() {
                if (DesktopOta::Installing()) return;
                NoteActivity();
                ApplyRotation((rotation_ + 1) % 4);
                Settings("desktop_screen", true).SetInt("rotation", rotation_);
                SystemOverlay::Post(SystemOverlay::Kind::Rotation,rotation_*90);
                ESP_LOGI(TAG, "Screen rotated clockwise to %u degrees", rotation_ * 90);
            });
        });
        boot_button_.OnClick([this]() {
            NoteActivity();
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting && !WifiStation::GetInstance().IsConnected()) {
                ResetWifiConfiguration();
            }
            if (!desktop_.Press(DeskKey::Boot)) app.ToggleChatState();
        });

        volume_up_button_.OnClick([this]() {
            NoteActivity();
            if (desktop_.Press(DeskKey::Prev)) return;
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() + 10;
            if (volume > 100) {
                volume = 100;
            }
            codec->SetOutputVolume(volume);
            if (Application::GetInstance().GetDeviceState()!=kDeviceStateIdle)
                GetDisplay()->ShowNotification(Lang::Strings::VOLUME+std::to_string(volume),1500);
            else if (!StoryRadio::Enabled()) SystemOverlay::Post(SystemOverlay::Kind::Volume,volume);
        });

        volume_up_button_.OnDoubleClick([this]() {
            NoteActivity();
            desktop_.Press(DeskKey::Calendar);
        });
        volume_down_button_.OnDoubleClick([this]() {
            NoteActivity();
            desktop_.Press(DeskKey::List);
        });
        volume_up_button_.OnLongPress([this]() {
            if (DesktopOta::Installing()) return;
            NoteActivity();
            GetAudioCodec()->SetOutputVolume(100);
            SystemOverlay::Post(SystemOverlay::Kind::Volume,100);
        });

        volume_down_button_.OnClick([this]() {
            NoteActivity();
            if (desktop_.Press(DeskKey::Next)) return;
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() - 10;
            if (volume < 0) {
                volume = 0;
            }
            codec->SetOutputVolume(volume);
            if (Application::GetInstance().GetDeviceState()!=kDeviceStateIdle)
                GetDisplay()->ShowNotification(Lang::Strings::VOLUME+std::to_string(volume),1500);
            else if (!StoryRadio::Enabled()) SystemOverlay::Post(SystemOverlay::Kind::Volume,volume);
        });

        volume_down_button_.OnLongPress([this]() {
            if (DesktopOta::Installing()) return;
            NoteActivity();
            GetAudioCodec()->SetOutputVolume(0);
            SystemOverlay::Post(SystemOverlay::Kind::Volume,0);
        });
    }

    void InitializeSt7789Display() {
        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_CS;
        io_config.dc_gpio_num = DISPLAY_DC;
        io_config.spi_mode = 3;
        io_config.pclk_hz = 80 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io_));

        ESP_LOGD(TAG, "Install LCD driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RES;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io_, &panel_config, &panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel_, DISPLAY_SWAP_XY));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y));
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_, true));

        display_ = new MuseDisplay(panel_io_, panel_, DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y,
            DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY, 
        {
            .text_font = &font_puhui_20_4,
            .icon_font = &font_awesome_20_4,
        });
    }

    void InitializeIot() {
        auto& thing_manager = iot::ThingManager::GetInstance();
        thing_manager.AddThing(iot::CreateThing("Speaker"));
        thing_manager.AddThing(iot::CreateThing("Screen"));
        thing_manager.AddThing(iot::CreateThing("Battery"));
    }

public:
    CoolKitDesktop() :
        boot_button_(BOOT_BUTTON_GPIO),
        volume_up_button_(VOLUME_UP_BUTTON_GPIO),
        volume_down_button_(VOLUME_DOWN_BUTTON_GPIO) {
        rtc_gpio_init(GPIO_NUM_21);
        rtc_gpio_set_direction(GPIO_NUM_21, RTC_GPIO_MODE_OUTPUT_ONLY);
        rtc_gpio_set_level(GPIO_NUM_21, 1);
        power_manager_ = new PowerManager(GPIO_NUM_38);
        InitializeSpi();
        InitializeSt7789Display();
        display_->SetEmotion("boot");
        NoteActivity();
        desktop_.Start(display_, [this]() { NoteActivity(); },
            [this](bool attention) { return UpdateStandby(attention); });
        const int orientation = Settings("desktop_screen").GetInt("rotation", 0);
        if (orientation > 0 && orientation < 4) ApplyRotation(orientation);
        InitializeButtons();
        InitializeIot();
        GetBacklight()->RestoreBrightness();
    }

    virtual AudioCodec* GetAudioCodec() override {
        static NoAudioCodecSimplex audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_SPK_GPIO_BCLK, AUDIO_I2S_SPK_GPIO_LRCK, AUDIO_I2S_SPK_GPIO_DOUT, AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_WS, AUDIO_I2S_MIC_GPIO_DIN);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }
    
    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }

    virtual bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        charging = power_manager_->IsCharging();
        discharging = power_manager_->IsDischarging();
        level = power_manager_->GetBatteryLevel();
        return level >= 0;
    }

    virtual void SetPowerSaveMode(bool enabled) override {
        if (!enabled) {
            NoteActivity();
        }
        std::lock_guard<std::mutex> lock(wifi_pm_mutex_);
        wifi_save_requested_ = enabled;
        WifiBoard::SetPowerSaveMode(enabled && !StoryRadio::Enabled() && !DesktopOta::Installing());
    }
};

DECLARE_BOARD(CoolKitDesktop);

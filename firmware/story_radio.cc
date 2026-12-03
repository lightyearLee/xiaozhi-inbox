#include "story_radio.h"
#include "desktop_ota.h"
#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "mcp_server.h"

#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <algorithm>
#include <atomic>
#include <type_traits>
#include <freertos/idf_additions.h>
#include <cstring>
#include <memory>
#include <mutex>
#include <strings.h>

#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

namespace StoryRadio {
namespace {
// MP3 stream published by https://www.funkidslive.com/player/story-quest/
constexpr char Station[] = "https://stream.rcs.revma.com/6m5ucmz3tm0uv?rp_source=1";
enum class State { Connecting, Playing, Retry };
std::atomic<State> state{State::Connecting};
std::atomic<bool> enabled{false}, alarm{false}, handoff{false};
std::atomic<unsigned> generation{0};
std::atomic<TickType_t> request_time{0}, foreground_tick{0};
std::mutex controls, speaker;
TaskHandle_t worker = nullptr;
std::string station_url = Station;

bool CanPlay(unsigned session) {
    return enabled && session == generation && !alarm && !DesktopOta::Installing() &&
           Application::GetInstance().GetDeviceState() == kDeviceStateIdle;
}

// The decoder and its input/output buffers live off the small audio-loop stack.
struct Stream {
    mp3dec_t decoder{};
    uint8_t input[8192];
    int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    std::vector<int16_t> mono;
    int buffered = 0;
    int phase = 0;
    int64_t weighted_sum = 0;
    unsigned skipped = 0;
    bool heard = false;

    bool Frame(unsigned session, AudioCodec* codec) {
        mp3dec_frame_info_t info{};
        const int samples = mp3dec_decode_frame(&decoder, input, buffered, pcm, &info);
        if (!info.frame_bytes) return false;
        buffered -= info.frame_bytes;
        memmove(input, input + info.frame_bytes, buffered);
        if (samples == 0) {
            skipped += info.frame_bytes;
            return skipped < 32768;
        }
        if (info.hz <= 0 || info.channels < 1 || info.channels > 2) return false;
        skipped = 0;
        mono.clear();
        // Keep the fractional phase between MP3 frames, including 44.1 kHz sources.
        const int rate = codec->output_sample_rate();
        for (int i = 0; i < samples; ++i) {
            const int a = pcm[i * info.channels];
            const int sample = info.channels == 2 ? (a + pcm[i * 2 + 1]) / 2 : a;
            int width = rate;
            while (width > 0) {
                const int part = std::min(width, info.hz - phase);
                weighted_sum += int64_t(sample) * part;
                phase += part;
                width -= part;
                if (phase == info.hz) {
                    mono.push_back(static_cast<int16_t>(weighted_sum / info.hz));
                    weighted_sum = 0;
                    phase = 0;
                }
            }
        }
        std::lock_guard<std::mutex> lock(speaker);
        if (!CanPlay(session)) return false;
        if (xTaskGetTickCount() - foreground_tick.load() < pdMS_TO_TICKS(350)) {
            // Foreground audio has the speaker; discard this live frame.
            return true;
        }
        if (!heard) ESP_LOGI("StoryQuest", "MP3 %d Hz, %d channel(s)", info.hz, info.channels);
        heard = true;
        state = State::Playing;
        codec->OutputData(mono);
        return true;
    }
};

struct Headers { std::string location, type; };
esp_err_t Header(esp_http_client_event_t* e) {
    if (e->event_id == HTTP_EVENT_ON_HEADER && e->header_key && e->header_value) {
        auto& headers = *static_cast<Headers*>(e->user_data);
        if (!strcasecmp(e->header_key, "Location")) headers.location = e->header_value;
        if (!strcasecmp(e->header_key, "Content-Type")) headers.type = e->header_value;
    }
    return ESP_OK;
}

bool Listen(unsigned session) {
    std::string url;
    {
        std::lock_guard<std::mutex> lock(controls);
        url = station_url;
    }
    for (int hop = 0; hop <= 4 && CanPlay(session); ++hop) {
        Headers headers;
        esp_http_client_config_t config{};
        config.url = url.c_str();
        config.timeout_ms = 5500;
        config.crt_bundle_attach = esp_crt_bundle_attach;
        config.event_handler = Header;
        config.user_data = &headers;
        config.user_agent = "CoolKitDesktop/StoryQuest";
        config.buffer_size = 4096;
        auto raw = esp_http_client_init(&config);
        if (!raw) return false;
        std::unique_ptr<std::remove_pointer_t<esp_http_client_handle_t>,
                        decltype(&esp_http_client_cleanup)> client(raw, esp_http_client_cleanup);
        esp_http_client_set_header(raw, "Icy-MetaData", "0");
        if (esp_http_client_open(raw, 0) != ESP_OK) return false;
        if (esp_http_client_fetch_headers(raw) < 0) return false;
        const int status = esp_http_client_get_status_code(raw);
        if (status >= 300 && status < 400 && headers.location.compare(0, 8, "https://") == 0) {
            url = headers.location;
            continue;
        }
        if (status != 200 || strncasecmp(headers.type.c_str(), "audio/mpeg", 10)) {
            ESP_LOGW("StoryQuest", "Unexpected stream response %d %.40s", status, headers.type.c_str());
            return false;
        }
        auto stream = std::make_unique<Stream>();
        mp3dec_init(&stream->decoder);
        auto codec = Board::GetInstance().GetAudioCodec();
        while (CanPlay(session)) {
            if (stream->buffered < 2048) {
                int n = esp_http_client_read(raw,
                    reinterpret_cast<char*>(stream->input + stream->buffered), 4096);
                if (n <= 0) break;
                stream->buffered += n;
                if (stream->buffered < 2048) continue;
            }
            if (!stream->Frame(session, codec)) break;
        }
        return stream->heard;
    }
    return false;
}

void Run(void*) {
    int retry_seconds = 1;
    for (;;) {
        if (!enabled) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            retry_seconds = 1;
            continue;
        }
        const unsigned session = generation;
        if (!CanPlay(session)) {
            if (handoff && xTaskGetTickCount() - request_time.load() >= pdMS_TO_TICKS(8000)) {
                auto& app = Application::GetInstance();
                if (app.GetDeviceState() == kDeviceStateListening && TakeVoiceHandoff())
                    app.ToggleChatState();
            }
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(150));
            continue;
        }
        handoff = false;
        state = State::Connecting;
        bool heard = Listen(session);
        if (CanPlay(session)) {
            state = State::Retry;
            if (heard) retry_seconds = 1;
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(retry_seconds * 1000));
            retry_seconds = std::min(retry_seconds * 2, 15);
        } else retry_seconds = 1;
    }
}
} // namespace

void UpdateSource(const std::string& url) {
    if (url.size() <= 8 || url.size() > 512 || url.compare(0, 8, "https://") != 0 ||
        url.find_first_of(" \r\n\t") != std::string::npos) return;
    std::lock_guard<std::mutex> lock(controls);
    station_url = url;
}

bool Enabled() { return enabled.load(); }
bool TakeVoiceHandoff() { return handoff.exchange(false) && Enabled(); }
void SetAlarm(bool ringing) { alarm = ringing; }
const char* Status() {
    switch (state.load()) {
    case State::Playing: return "正在直播";
    case State::Retry: return "连接中断，正在重试";
    default: return "正在连接";
    }
}

bool SetEnabled(bool on, bool voice) {
    std::lock_guard<std::mutex> lock(controls);
    if (on && !worker &&
        xTaskCreateWithCaps(Run, "story-radio", 32768, nullptr, 3, &worker,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) return false;
    request_time = xTaskGetTickCount();
    handoff = on && voice;
    if (enabled != on) {
        ++generation;
        state = State::Connecting;
        enabled = on;
        ESP_LOGI("StoryQuest", "Radio %s", on ? "on" : "off");
    }
    if (worker) xTaskNotifyGive(worker);
    return true;
}

void OutputForeground(AudioCodec* codec, std::vector<int16_t>& pcm, int floor) {
    std::lock_guard<std::mutex> lock(speaker);
    if (floor > 0) codec->OutputReminderData(pcm, floor);
    else codec->OutputData(pcm);
    foreground_tick = xTaskGetTickCount();
}

void Register() {
    auto& mcp = McpServer::GetInstance();
    mcp.AddTool("self.radio.play_english_stories",
        "用户说播放英文故事、听英文故事电台或 Story Quest 时调用，播放 Fun Kids 英文故事直播。",
        PropertyList(), [](const PropertyList&) -> ReturnValue {
            if (!SetEnabled(true, true)) throw std::runtime_error("无法启动电台");
            return std::string("准备连接英文故事电台");
        });
    mcp.AddTool("self.radio.stop",
        "关闭或停止正在播放的英文故事电台。", PropertyList(),
        [](const PropertyList&) -> ReturnValue { SetEnabled(false); return true; });
}
} // namespace StoryRadio

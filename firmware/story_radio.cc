#include "story_radio.h"
#include "desktop_ota.h"
#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "mcp_server.h"

#include <esp_aac_dec.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/stream_buffer.h>
#include <algorithm>
#include <atomic>
#include <type_traits>
#include <freertos/idf_additions.h>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <strings.h>

#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

namespace StoryRadio {
namespace {
// Two live renditions listed by Radioplayer for Fun Kids Story Quest (station 1504).
constexpr char DefaultAac[] = "https://stream.rcs.revma.com/nr16mnbmh5zuv?rp_source=1";
constexpr char DefaultMp3[] = "https://stream.rcs.revma.com/9q1edfcmh5zuv?rp_source=1";
constexpr size_t CacheBytes = 192 * 1024;
constexpr unsigned StartMs = 3200;
constexpr char Tag[] = "StoryQuest";
enum class State { Buffering, Playing, Unavailable };
std::atomic<State> state{State::Buffering};
std::atomic<bool> enabled{false}, alarm{false}, handoff{false};
std::atomic<unsigned> generation{0};
std::atomic<TickType_t> request_time{0}, foreground_tick{0};
std::mutex controls, speaker;
TaskHandle_t worker = nullptr;
TaskHandle_t network_worker = nullptr;
std::string live_aac = DefaultAac, live_mp3 = DefaultMp3;

bool Active(unsigned session) {
    return enabled && session == generation && !DesktopOta::Installing();
}

bool CanPlay(unsigned session) {
    return Active(session) && !alarm &&
           Application::GetInstance().GetDeviceState() == kDeviceStateIdle &&
           xTaskGetTickCount() - foreground_tick.load() >= pdMS_TO_TICKS(350);
}

// The decoder and its input/output buffers live off the small audio-loop stack.
struct Stream {
    mp3dec_t decoder{};
    void* aac = nullptr;
    uint8_t input[8192];
    int16_t pcm[4096]; // HE-AAC stereo, 2048 output samples per channel.
    std::vector<int16_t> mono;
    size_t buffered = 0;
    int phase = 0;
    int64_t weighted_sum = 0;
    bool heard = false;
    int sample_rate = 0;
    unsigned skipped = 0;
    ~Stream() { if (aac) esp_aac_dec_close(aac); }

    void Consume(size_t n) {
        buffered -= n;
        memmove(input, input + n, buffered);
    }

    // Returns zero for incomplete input, negative for irrecoverable format errors.
    int Frame(unsigned session, AudioCodec* codec, bool build_reserve) {
        int samples = 0, hz = 0, channels = 0;
        size_t used = 0;
        if (aac) {
            if (buffered < 7) return 0;
            size_t pos = 0;
            while (pos + 7 <= buffered &&
                   !(input[pos] == 0xff && (input[pos + 1] & 0xf6) == 0xf0 &&
                     ((input[pos + 2] >> 2) & 15) < 13)) ++pos;
            if (pos) {
                used = pos;
            } else {
                size_t len = ((input[3] & 3) << 11) | (input[4] << 3) | (input[5] >> 5);
                if (len < ((input[1] & 1) ? 7u : 9u)) {
                    used = 1;
                } else {
                    if (len > buffered) return 0;
                    esp_audio_dec_in_raw_t raw{};
                    raw.buffer = input;
                    raw.len = len;
                    esp_audio_dec_out_frame_t frame{};
                    frame.buffer = reinterpret_cast<uint8_t*>(pcm);
                    frame.len = sizeof(pcm);
                    esp_audio_dec_info_t info{};
                    const auto err = esp_aac_dec_decode(aac, &raw, &frame, &info);
                    used = len;
                    if (err == ESP_AUDIO_ERR_OK && info.bits_per_sample == 16 &&
                        info.channel >= 1 && info.channel <= 2 && frame.decoded_size <= sizeof(pcm)) {
                        channels = info.channel;
                        hz = info.sample_rate;
                        samples = frame.decoded_size / (channels * sizeof(int16_t));
                    }
                }
            }
        } else {
            // minimp3 needs several complete frames for initial synchronization.
            if (buffered < 2048) return 0;
            mp3dec_frame_info_t info{};
            samples = mp3dec_decode_frame(&decoder, input, buffered, pcm, &info);
            used = info.frame_bytes;
            if (!used) return 0;
            hz = info.hz;
            channels = info.channels;
        }
        Consume(used);
        if (!samples) {
            skipped += used;
            return skipped > 32000 ? -1 : 1;
        }
        if (hz <= 0 || hz > 96000 || channels < 1 || channels > 2) return -1;
        if (sample_rate != hz) {
            sample_rate = hz;
            phase = 0;
            weighted_sum = 0;
        }
        skipped = 0;
        mono.clear();
        // Keep the fractional phase between MP3 frames, including 44.1 kHz sources.
        const int output_rate = codec->output_sample_rate();
        const int rate = output_rate + (build_reserve ? output_rate / 40 : 0);
        for (int i = 0; i < samples; ++i) {
            const int a = pcm[i * channels];
            const int sample = channels == 2 ? (a + pcm[i * 2 + 1]) / 2 : a;
            int width = rate;
            while (width > 0) {
                const int part = std::min(width, hz - phase);
                weighted_sum += int64_t(sample) * part;
                phase += part;
                width -= part;
                if (phase == hz) {
                    mono.push_back(static_cast<int16_t>(weighted_sum / hz));
                    weighted_sum = 0;
                    phase = 0;
                }
            }
        }
        while (Active(session)) {
            {
                std::lock_guard<std::mutex> lock(speaker);
                if (CanPlay(session)) {
                    if (!heard) ESP_LOGI(Tag, "Live %s %d Hz, %d channel(s)", aac ? "AAC" : "MP3", hz, channels);
                    heard = true;
                    state = State::Playing;
                    codec->OutputData(mono);
                    return true;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        return -1;
    }
};

struct Live {
    Live(std::string url, unsigned session, bool aac)
        : url(std::move(url)), session(session), aac(aac) {}
    ~Live() { if (queue) vStreamBufferDelete(queue); }
    bool Init() {
        memory.reset(static_cast<uint8_t*>(
            heap_caps_malloc(CacheBytes + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
        if (!memory) return false;
        queue = xStreamBufferCreateStatic(CacheBytes + 1, 1, memory.get(), &storage);
        return queue != nullptr;
    }
    bool Continue() const { return Active(session) && !cancelled; }

    const std::string url;
    const unsigned session;
    const bool aac;
    std::unique_ptr<uint8_t, decltype(&free)> memory{nullptr, free};
    StaticStreamBuffer_t storage{};
    StreamBufferHandle_t queue = nullptr;
    std::atomic<bool> cancelled{false}, finished{false};
};

struct Headers { std::string location, type; bool metadata = false; };
esp_err_t Header(esp_http_client_event_t* e) {
    if (e->event_id != HTTP_EVENT_ON_HEADER || !e->header_key || !e->header_value) return ESP_OK;
    auto& h = *static_cast<Headers*>(e->user_data);
    if (!strcasecmp(e->header_key, "Location")) h.location = e->header_value;
    if (!strcasecmp(e->header_key, "Content-Type")) h.type = e->header_value;
    if (!strcasecmp(e->header_key, "icy-metaint")) h.metadata = atoi(e->header_value) > 0;
    return ESP_OK;
}

bool Https(const std::string& url) {
    return url.size() > 8 && url.size() <= 3072 && url.compare(0, 8, "https://") == 0 &&
           url.find_first_of(" \r\n\t") == std::string::npos;
}

// Return the number of bytes accepted before disconnect, including a partial last read.
size_t ReceiveLive(Live& live) {
    uint8_t packet[1024];
    std::string url = live.url; // Obtain a fresh CDN redirect on every reconnect.
    size_t received = 0;
    for (int hop = 0; hop <= 4 && live.Continue(); ++hop) {
        Headers headers;
        esp_http_client_config_t config{};
        config.url = url.c_str();
        config.timeout_ms = 4800;
        config.disable_auto_redirect = true;
        config.crt_bundle_attach = esp_crt_bundle_attach;
        config.event_handler = Header;
        config.user_data = &headers;
        config.user_agent = "CoolKitDesktop/StoryQuestLive";
        config.buffer_size = 4096;
        auto raw = esp_http_client_init(&config);
        if (!raw) break;
        std::unique_ptr<std::remove_pointer_t<esp_http_client_handle_t>,
                        decltype(&esp_http_client_cleanup)> client(raw, esp_http_client_cleanup);
        esp_http_client_set_header(raw, "Icy-MetaData", "0");
        esp_http_client_set_header(raw, "Accept-Encoding", "identity");
        if (esp_http_client_open(raw, 0) != ESP_OK || esp_http_client_fetch_headers(raw) < 0) break;
        const int status = esp_http_client_get_status_code(raw);
        if (status >= 300 && status < 400 && Https(headers.location)) {
            url = std::move(headers.location);
            continue;
        }
        if (status != 200 || headers.metadata ||
            strncasecmp(headers.type.c_str(), live.aac ? "audio/aac" : "audio/mpeg", live.aac ? 9 : 10)) {
            ESP_LOGW(Tag, "Live source HTTP %d (%.32s)", status, headers.type.c_str());
            break;
        }
        while (live.Continue()) {
            int n = esp_http_client_read(raw, reinterpret_cast<char*>(packet), sizeof(packet));
            if (n <= 0) break;
            size_t sent = 0;
            while (live.Continue() && sent < static_cast<size_t>(n)) {
                sent += xStreamBufferSend(live.queue, packet + sent, n - sent, pdMS_TO_TICKS(50));
            }
            received += sent;
        }
        break;
    }
    return received;
}

std::atomic<Live*> network_job{nullptr};
void NetworkLoop(void*) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        auto* live = network_job.load();
        if (!live) continue;
        while (live->Continue()) {
            const size_t bytes = ReceiveLive(*live);
            if (!live->Continue() || bytes < (live->aac ? 18000u : 48000u)) break;
            ESP_LOGW(Tag, "Live connection interrupted, %u bytes in reserve",
                     unsigned(xStreamBufferBytesAvailable(live->queue)));
            // Keep playing the queued audio while obtaining a new live connection.
        }
        network_job = nullptr;
        live->finished = true;
    }
}

void PlayLive(const std::string& url, unsigned session, bool aac) {
    Live live(url, session, aac);
    if (!live.Init()) return;
    auto stream = std::make_unique<Stream>();
    if (aac) {
        esp_aac_dec_cfg_t cfg = ESP_AAC_DEC_CONFIG_DEFAULT();
        cfg.aac_plus_enable = true;
        if (esp_aac_dec_open(&cfg, sizeof(cfg), &stream->aac) != ESP_AUDIO_ERR_OK) return;
    } else {
        mp3dec_init(&stream->decoder);
    }
    network_job = &live;
    xTaskNotifyGive(network_worker);
    auto codec = Board::GetInstance().GetAudioCodec();
    const unsigned bytes_per_second = aac ? 6000 : 16000;
    unsigned target_ms = StartMs, underruns = 0;
    bool priming = true, build_reserve = true;
    const auto start = xTaskGetTickCount();
    state = State::Buffering;
    while (Active(session)) {
        const size_t queued = xStreamBufferBytesAvailable(live.queue);
        if (!CanPlay(session)) {
            vTaskDelay(pdMS_TO_TICKS(30));
            continue;
        }
        if (priming) {
            if (!live.finished && queued + stream->buffered < bytes_per_second * target_ms / 1000) {
                if (!stream->heard && xTaskGetTickCount() - start > pdMS_TO_TICKS(15000)) break;
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            priming = false;
        }
        if (stream->buffered < sizeof(stream->input)) {
            stream->buffered += xStreamBufferReceive(live.queue, stream->input + stream->buffered,
                                                     sizeof(stream->input) - stream->buffered, 0);
        }
        const size_t available = xStreamBufferBytesAvailable(live.queue) + stream->buffered;
        if (available < 4 * bytes_per_second) build_reserve = true;
        if (available > 8 * bytes_per_second) build_reserve = false;
        const int result = stream->Frame(session, codec, build_reserve);
        if (result < 0) break;
        if (result == 0) {
            if (live.finished || stream->buffered == sizeof(stream->input)) break;
            // A packet on the next scheduling tick should not trigger a full rebuffer.
            auto n = xStreamBufferReceive(live.queue, stream->input + stream->buffered,
                                          sizeof(stream->input) - stream->buffered, pdMS_TO_TICKS(70));
            stream->buffered += n;
            if (!n) {
                target_ms = std::min(target_ms * 2, 10000u);
                priming = true;
                state = State::Buffering;
                ESP_LOGW(Tag, "Live underrun %u, refill %u ms", ++underruns, target_ms);
                if (underruns >= 3 && !aac) break; // Retry the lower bitrate.
            }
        }
    }
    live.cancelled = true;
    while (!live.finished) vTaskDelay(pdMS_TO_TICKS(20));
}

void Run(void*) {
    for (;;) {
        if (!enabled) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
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
        std::string aac, mp3;
        {
            std::lock_guard<std::mutex> lock(controls);
            aac = live_aac;
            mp3 = live_mp3;
        }
        PlayLive(aac, session, true);
        if (Active(session)) PlayLive(mp3, session, false);
        if (Active(session)) {
            state = State::Unavailable;
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000));
        }
    }
}
} // namespace

void UpdateLiveSources(std::string aac, std::string mp3) {
    std::lock_guard<std::mutex> lock(controls);
    if (Https(aac) && aac.size() <= 512) live_aac = std::move(aac);
    if (Https(mp3) && mp3.size() <= 512) live_mp3 = std::move(mp3);
}

bool Enabled() { return enabled.load(); }
bool TakeVoiceHandoff() { return handoff.exchange(false) && Enabled(); }
void SetAlarm(bool ringing) { alarm = ringing; }
const char* Status() {
    switch (state.load()) {
    case State::Playing: return "正在播放";
    case State::Unavailable: return "连接失败，稍后重试";
    default: return "正在缓冲";
    }
}

bool SetEnabled(bool on, bool voice) {
    std::lock_guard<std::mutex> lock(controls);
    if (on && !network_worker &&
        xTaskCreateWithCaps(NetworkLoop, "story-net", 12288, nullptr, 3, &network_worker,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) return false;
    if (on && !worker &&
        xTaskCreateWithCaps(Run, "story-radio", 32768, nullptr, 3, &worker,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) return false;
    request_time = xTaskGetTickCount();
    handoff = on && voice;
    if (enabled != on) {
        ++generation;
        state = State::Buffering;
        enabled = on;
        ESP_LOGI(Tag, "Live radio %s", on ? "on" : "off");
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
        "用户说播放英文故事、听英文故事电台或 Story Quest 时调用，播放 Fun Kids 英文故事直播电台。",
        PropertyList(), [](const PropertyList&) -> ReturnValue {
            if (!SetEnabled(true, true)) throw std::runtime_error("无法启动电台");
            return std::string("准备连接英文故事电台");
        });
    mcp.AddTool("self.radio.stop",
        "关闭或停止正在播放的英文故事电台。", PropertyList(),
        [](const PropertyList&) -> ReturnValue { SetEnabled(false); return true; });
}
} // namespace StoryRadio

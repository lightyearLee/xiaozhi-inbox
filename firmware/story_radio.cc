#include "story_radio.h"
#include "radio_policy.h"
#include <wifi_station.h>
#include "desktop_ota.h"
#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "mcp_server.h"

#include <esp_aac_dec.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_wifi.h>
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
#include <new>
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
constexpr size_t CacheSizes[] = {768 * 1024, 512 * 1024, 384 * 1024, 192 * 1024};
using RadioPolicy::StartMs;
constexpr char Tag[] = "StoryQuest";
std::atomic<State> state{State::Connecting};
std::atomic<unsigned> reserve_ms{0}, audio_level{0}, progress{0};
std::atomic<unsigned> sleep_deadline{0}, sleep_started{0}, screen_off_deadline{0};
std::atomic<bool> enabled{false}, alarm{false}, handoff{false};
std::atomic<unsigned> generation{0};
std::atomic<TickType_t> request_time{0}, foreground_tick{0};
std::mutex controls, speaker;
TaskHandle_t worker = nullptr;
TaskHandle_t network_worker = nullptr;
TaskHandle_t output_worker = nullptr;
std::string live_aac = DefaultAac, live_mp3 = DefaultMp3;

unsigned NowSeconds() {
    return static_cast<unsigned>(esp_timer_get_time() / 1000000);
}

unsigned SleepSeconds() {
    const auto deadline = sleep_deadline.load();
    const auto now = NowSeconds();
    return deadline > now ? deadline - now : 0;
}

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
    int reserve_adjustment = 0;
    int sample_rate = 0;
    unsigned skipped = 0;
    ~Stream() { if (aac) esp_aac_dec_close(aac); }

    void Consume(size_t n) {
        buffered -= n;
        memmove(input, input + n, buffered);
    }

    // Returns zero for incomplete input, negative for irrecoverable format errors.
    int Frame(int output_rate, int target_adjustment) {
        mono.clear();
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
        // Move at most 0.1 percentage points per frame. Build reserve slowly on
        // live-paced servers and reduce accumulated latency after a long burst.
        reserve_adjustment += std::clamp(target_adjustment - reserve_adjustment, -1, 1);
        const int rate = output_rate + output_rate * reserve_adjustment / 1000;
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
        return 1;
    }
};

struct Live {
    Live(std::string url, unsigned session, bool aac)
        : url(std::move(url)), session(session), aac(aac) {}
    ~Live() {
        if (queue) vStreamBufferDelete(queue);
        if (pcm_queue) vStreamBufferDelete(pcm_queue);
    }
    bool Init(unsigned rate) {
        for (const auto size : CacheSizes) {
            if (size>192*1024 && heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)<size+512*1024) continue;
            memory.reset(static_cast<uint8_t*>(
                heap_caps_malloc(size + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
            if (!memory) continue;
            ESP_LOGI(Tag, "Live cache %u KiB", unsigned(size/1024));
            queue = xStreamBufferCreateStatic(size + 1, 1, memory.get(), &storage);
            break;
        }
        pcm_bytes_per_second = rate * sizeof(int16_t);
        const size_t pcm_capacity = (rate * 480 / 1000) * sizeof(int16_t);
        pcm_memory.reset(static_cast<uint8_t*>(
            heap_caps_malloc(pcm_capacity + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
        if (pcm_memory)
            pcm_queue = xStreamBufferCreateStatic(pcm_capacity + 1, 1, pcm_memory.get(), &pcm_storage);
        return queue && pcm_queue;
    }
    unsigned PcmMs() const {
        return xStreamBufferBytesAvailable(pcm_queue) * 1000 / pcm_bytes_per_second;
    }
    bool Continue() const { return Active(session) && !cancelled; }

    const std::string url;
    const unsigned session;
    const bool aac;
    std::unique_ptr<uint8_t, decltype(&free)> memory{nullptr, free};
    std::unique_ptr<uint8_t, decltype(&free)> pcm_memory{nullptr, free};
    StaticStreamBuffer_t storage{}, pcm_storage{};
    StreamBufferHandle_t queue = nullptr, pcm_queue = nullptr;
    unsigned pcm_bytes_per_second = 0;
    std::atomic<bool> cancelled{false}, finished{false}, output_finished{false}, heard{false};
    std::atomic<unsigned> attempts{0};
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
    uint8_t packet[512];
    std::string url = live.url; // Obtain a fresh CDN redirect on every reconnect.
    size_t received = 0;
    for (int hop = 0; hop <= 4 && live.Continue(); ++hop) {
        Headers headers;
        esp_http_client_config_t config{};
        config.url = url.c_str();
        config.timeout_ms = RadioPolicy::ReadMs;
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
        unsigned timeouts = 0, retries = 0;
        while (live.Continue()) {
            if (!timeouts) retries=RadioPolicy::ReadRetries(reserve_ms.load());
            const int n = esp_http_client_read(raw, reinterpret_cast<char*>(packet), sizeof(packet));
            if (n == -ESP_ERR_HTTP_EAGAIN && WifiStation::GetInstance().IsConnected() &&
                timeouts++ < retries) {
                continue;
            }
            if (n <= 0) break;
            timeouts = 0;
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
        unsigned short_reads=0;
        bool received_stream=false;
        while (live->Continue()) {
            auto& wifi=WifiStation::GetInstance();
            if (!wifi.IsConnected()) {
                state=State::Reconnecting;
                while (live->Continue() && !wifi.IsConnected())
                    vTaskDelay(pdMS_TO_TICKS(100));
                short_reads=0;
                continue;
            }
            const DesktopOta::BackgroundNetwork use;
            if (!use) break;
            const size_t bytes = ReceiveLive(*live);
            if (!live->Continue()) break;
            ++live->attempts;
            const unsigned queued=xStreamBufferBytesAvailable(live->queue);
            ESP_LOGW(Tag, "Live connection interrupted, %u bytes in reserve",queued);
            if (bytes >= (live->aac ? 18000u : 48000u)) {
                received_stream=true;
                short_reads=0;
                continue;
            }
            if (!wifi.IsConnected()) continue;
            // Keep the existing AAC queue across reconnects, including brief failures.
            ++short_reads;
            if (short_reads >= (received_stream ? 3u : 1u) && queued < (live->aac ? 18000u : 48000u)) break;
            if (!received_stream && short_reads>=2) break;
            for (int tick=0; tick<5 && live->Continue() && wifi.IsConnected(); ++tick)
                vTaskDelay(pdMS_TO_TICKS(100));
        }
        network_job = nullptr;
        live->finished = true;
    }
}

std::atomic<Live*> output_job{nullptr};

bool WifiConnected() {
    return WifiStation::GetInstance().IsConnected();
}

void OutputLoop(void*) {
    auto* codec = Board::GetInstance().GetAudioCodec();
    const unsigned rate = codec->output_sample_rate();
    std::vector<int16_t> samples(rate / 50); // 20 ms lets foreground audio take over promptly.
    unsigned last_session=0;
    int64_t previous_end=0;
    RadioPolicy::Refill refill;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        auto* live = output_job.load();
        if (!live) continue;
        if (last_session!=live->session) {
            last_session=live->session;
            previous_end=0;
            refill={};
        }
        unsigned underruns = 0;
        bool priming = true;
        int64_t gap_start = 0;
        unsigned total_gap_ms = 0;
        int gain = 0;
        int16_t tail = 0;
        while (live->Continue()) {
            if (!CanPlay(live->session)) {
                gain = 0;
                tail = 0;
                if (gap_start) {
                    total_gap_ms += (esp_timer_get_time() - gap_start) / 1000;
                    gap_start = 0;
                }
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            if (priming && !refill.Ready(live->PcmMs(),
                    xStreamBufferBytesAvailable(live->queue)*1000/(live->aac ? 6000u : 16000u),live->finished)) {
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            samples.resize(rate / 50);
            std::unique_lock<std::mutex> lock(speaker);
            if (!CanPlay(live->session)) continue;
            const size_t bytes = xStreamBufferReceive(live->pcm_queue,
                samples.data(), samples.size() * sizeof(int16_t), 0);
            if (!bytes) {
                if (live->finished) {
                    lock.unlock();
                    vTaskDelay(pdMS_TO_TICKS(10));
                    continue;
                }
                const int64_t now = esp_timer_get_time();
                refill.Underrun(now);
                gap_start = now;
                gain = 0;
                priming = true;
                audio_level = 0;
                state = live->attempts ? State::Reconnecting : State::Buffering;
                ESP_LOGW(Tag, "Live underrun %u, refill target %u ms", ++underruns, refill.target);
                continue;
            }
            if (gap_start) {
                total_gap_ms += (esp_timer_get_time() - gap_start) / 1000;
                gap_start = 0;
            }
            priming = false;
            samples.resize(bytes / sizeof(int16_t));
            const auto sleep = SleepSeconds();
            const int target = sleep_deadline && sleep < 60 ? int(sleep * 100 / 60) : 100;
            const int next_gain = gain + std::clamp(target - gain, -25, 25);
            unsigned peak = 0;
            for (size_t i = 0; i < samples.size(); ++i) {
                const int fade = gain + (next_gain - gain) * int(i + 1) / int(samples.size());
                samples[i] = samples[i] * fade / 100;
                peak = std::max(peak, unsigned(std::abs(int(samples[i]))));
            }
            gain = next_gain;
            tail = samples.back();
            audio_level = std::min(100u, peak * unsigned(codec->output_volume()) / 32768);
            if (!live->heard.exchange(true)) {
                if (previous_end) ESP_LOGI(Tag,"Live between streams %u ms",unsigned((esp_timer_get_time()-previous_end)/1000));
                ESP_LOGI(Tag, "Live %s playing at %u Hz", live->aac ? "AAC" : "MP3", rate);
            }
            state = State::Playing;
            codec->OutputData(samples);
        }
        {
            std::lock_guard<std::mutex> lock(speaker);
            if (tail && generation == live->session + 1 && !enabled && !alarm &&
                !DesktopOta::Installing() && Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
                samples.resize(rate / 50);
                for (size_t i = 0; i < samples.size(); ++i)
                    samples[i] = tail * int(samples.size() - i - 1) / int(samples.size());
                codec->OutputData(samples);
            }
        }
        if (gap_start) total_gap_ms += (esp_timer_get_time() - gap_start) / 1000;
        if (live->heard) previous_end=esp_timer_get_time();
        if (live->heard) ESP_LOGI(Tag, "Live output gaps %u, cumulative %u ms", underruns, total_gap_ms);
        audio_level = 0;
        output_job = nullptr;
        live->output_finished = true;
    }
}

bool PlayLive(const std::string& url, unsigned session, bool aac) {
    Live live(url, session, aac);
    const int rate = Board::GetInstance().GetAudioCodec()->output_sample_rate();
    if (!live.Init(rate)) return false;
    void* memory = heap_caps_malloc(sizeof(Stream), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!memory) return false;
    const auto release = [](Stream* stream) {
        stream->~Stream();
        free(stream);
    };
    std::unique_ptr<Stream, decltype(release)> stream(new (memory) Stream(), release);
    stream->mono.reserve(rate / 8);
    if (aac) {
        esp_aac_dec_cfg_t cfg = ESP_AAC_DEC_CONFIG_DEFAULT();
        cfg.aac_plus_enable = true;
        if (esp_aac_dec_open(&cfg, sizeof(cfg), &stream->aac) != ESP_AUDIO_ERR_OK) return false;
    } else {
        mp3dec_init(&stream->decoder);
    }
    network_job = &live;
    output_job = &live;
    xTaskNotifyGive(network_worker);
    xTaskNotifyGive(output_worker);
    const unsigned bytes_per_second = aac ? 6000 : 16000;
    auto start = esp_timer_get_time();
    int64_t pause_since = 0, next_report=start+10000000;
    bool started = false, go_live = false;
    state = State::Connecting;
    while (live.Continue()) {
        if (sleep_deadline && !SleepSeconds()) {
            SetEnabled(false);
            break;
        }
        const auto now = esp_timer_get_time();
        const size_t available = xStreamBufferBytesAvailable(live.queue) + stream->buffered;
        const unsigned compressed_ms = available * 1000 / bytes_per_second;
        reserve_ms = compressed_ms + live.PcmMs();
        if (now>=next_report) {
            ESP_LOGI(Tag, "Live reserve %u ms, PCM %u ms, reconnects %u",
                     reserve_ms.load(),live.PcmMs(),live.attempts.load());
            next_report=now+10000000;
        }
        if (!CanPlay(session)) {
            if (!pause_since) pause_since = now;
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (pause_since && now - pause_since > 15000000 && live.heard) {
            go_live = true;
            break;
        }
        pause_since = 0;
        if (!started) {
            if (!WifiConnected()) start=now;
            if (available) state = State::Buffering;
            progress = std::min(100u, compressed_ms * 100 / StartMs);
            if (compressed_ms < StartMs && !live.finished && now - start < 15000000) {
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            if (compressed_ms < 600) break;
            started = true;
            progress = 100;
        }
        if (stream->buffered < sizeof(stream->input)) {
            stream->buffered += xStreamBufferReceive(live.queue, stream->input + stream->buffered,
                                                     sizeof(stream->input) - stream->buffered, 0);
        }
        const int adjustment = RadioPolicy::Adjustment(compressed_ms);
        const int result = stream->Frame(rate, adjustment);
        if (result < 0) break;
        if (result == 0) {
            if (live.finished || stream->buffered == sizeof(stream->input)) {
                if (live.finished && live.PcmMs()) {
                    vTaskDelay(pdMS_TO_TICKS(20));
                    continue;
                }
                break;
            }
            if (live.attempts && !live.PcmMs()) state = State::Reconnecting;
            stream->buffered += xStreamBufferReceive(live.queue, stream->input + stream->buffered,
                sizeof(stream->input) - stream->buffered, pdMS_TO_TICKS(35));
            continue;
        }
        const auto* pcm = reinterpret_cast<const uint8_t*>(stream->mono.data());
        const auto size = stream->mono.size() * sizeof(int16_t);
        for (size_t sent = 0; sent < size && live.Continue() && CanPlay(session);) {
            sent += xStreamBufferSend(live.pcm_queue, pcm + sent, size - sent, pdMS_TO_TICKS(25));
        }
    }
    live.cancelled = true;
    while (!live.finished || !live.output_finished) vTaskDelay(pdMS_TO_TICKS(20));
    return go_live;
}

void Run(void*) {
    unsigned failures = 0, previous_session = 0;
    for (;;) {
        if (!enabled) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        const unsigned session = generation;
        if (session != previous_session) {
            failures = 0;
            previous_session = session;
        }
        if (sleep_deadline && !SleepSeconds()) {
            SetEnabled(false);
            continue;
        }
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
        if (PlayLive(aac, session, true)) continue;
        if (Active(session) && PlayLive(mp3, session, false)) continue;
        if (Active(session)) {
            reserve_ms = 0;
            progress = 0;
            state = State::Reconnecting;
            const unsigned wait_ms = 1000u << std::min(failures++, 3u);
            const auto until = xTaskGetTickCount() + pdMS_TO_TICKS(wait_ms);
            bool was_connected = WifiConnected();
            do {
                if (sleep_deadline && !SleepSeconds()) break;
                if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250))) break;
                const bool connected = WifiConnected();
                if (connected && !was_connected) break;
                was_connected = connected;
            } while (Active(session) && static_cast<int32_t>(until - xTaskGetTickCount()) > 0);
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
Playback GetPlayback() {
    return {state, reserve_ms, audio_level, progress, SleepSeconds()};
}

SleepDisplay GetSleepDisplay() {
    if (!enabled) return SleepDisplay::Normal;
    const auto now = NowSeconds();
    const auto screen_off = screen_off_deadline.load();
    if (screen_off && now >= screen_off) return SleepDisplay::Off;
    if (!sleep_deadline) return SleepDisplay::Normal;
    const unsigned elapsed = now - sleep_started.load();
    if (elapsed >= 600) return SleepDisplay::Off;
    if (elapsed >= 300) return SleepDisplay::Dim;
    if (elapsed >= 180) return SleepDisplay::Quiet;
    return SleepDisplay::Normal;
}

bool SetEnabled(bool on, bool voice) {
    std::lock_guard<std::mutex> lock(controls);
    if (on && !network_worker &&
        xTaskCreateWithCaps(NetworkLoop, "story-net", 12288, nullptr, 3, &network_worker,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) return false;
    if (on && !output_worker &&
        xTaskCreateWithCaps(OutputLoop, "story-output", 8192, nullptr, 4, &output_worker,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) return false;
    if (on && !worker &&
        xTaskCreateWithCaps(Run, "story-radio", 32768, nullptr, 3, &worker,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) return false;
    request_time = xTaskGetTickCount();
    handoff = on && voice;
    if (enabled != on) {
        ++generation;
        state = State::Connecting;
        reserve_ms = 0;
        progress = 0;
        if (!on) {
            sleep_deadline = 0;
            screen_off_deadline = 0;
        }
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
        "用户说播放英文故事、听英文故事电台或 Story Quest 时调用，播放 Fun Kids 英文故事直播电台。若用户同时指定自动关闭时间，使用 self.radio.sleep。",
        PropertyList(), [](const PropertyList&) -> ReturnValue {
            if (!SetEnabled(true, true)) throw std::runtime_error("无法启动电台");
            return std::string("准备连接英文故事电台");
        });
    mcp.AddTool("self.radio.sleep",
        "开始或延长英文故事的睡眠定时。用户说播放故事后自动关闭或再听几分钟时调用。把时长换算成分钟，时间到静默关闭电台。",
        PropertyList({Property("minutes", kPropertyTypeInteger, 1, 180)}),
        [](const PropertyList& p) -> ReturnValue {
            if (!SetEnabled(true, true)) throw std::runtime_error("无法启动电台");
            const auto minutes = p["minutes"].value<int>();
            const auto now = NowSeconds();
            sleep_started = now;
            sleep_deadline = now + minutes * 60;
            return std::string("英文故事将在 ") + std::to_string(minutes) + " 分钟后关闭";
        });
    mcp.AddTool("self.radio.cancel_sleep",
        "取消英文故事的自动关闭定时，继续直播。普通闹钟和倒计时请使用时钟工具。",
        PropertyList(), [](const PropertyList&) -> ReturnValue { sleep_deadline = 0; return true; });
    mcp.AddTool("self.radio.screen_off_after",
        "设置英文故事电台在指定分钟后熄屏，继续播放。需要播放英文故事时也可直接调用。",
        PropertyList({Property("minutes", kPropertyTypeInteger, 1, 180)}),
        [](const PropertyList& p) -> ReturnValue {
            if (!SetEnabled(true, true)) throw std::runtime_error("无法启动电台");
            const auto minutes = p["minutes"].value<int>();
            screen_off_deadline = NowSeconds() + minutes * 60;
            return std::string("英文故事将在 ") + std::to_string(minutes) + " 分钟后熄屏并继续播放";
        });
    mcp.AddTool("self.radio.stop",
        "关闭或停止正在播放的英文故事电台。", PropertyList(),
        [](const PropertyList&) -> ReturnValue { SetEnabled(false); return true; });
}
} // namespace StoryRadio

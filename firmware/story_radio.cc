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
// Fun Kids Story Quest RSS episode IDs served by Omny’s public media endpoint.
const std::vector<std::string> BuiltInEpisodes{
    "https://omny.mc.tritondigital.com/OMNY_STORYQUEST_PODCAST_P/media/d/clips/289ceca7-bef3-48af-9f74-a4ba0095cab1/e50c88c5-ba65-4dda-97b5-abc900f1c59d/c3fde13b-7b4d-466b-bd88-b4e800e713fe/audio.mp3?utm_source=Podcast&in_playlist=37b81d29-f765-456d-8d36-abc900f24178",
    "https://omny.mc.tritondigital.com/OMNY_STORYQUEST_PODCAST_P/media/d/clips/289ceca7-bef3-48af-9f74-a4ba0095cab1/e50c88c5-ba65-4dda-97b5-abc900f1c59d/71a3a683-0d75-4f8b-af07-b4e500eef127/audio.mp3?utm_source=Podcast&in_playlist=37b81d29-f765-456d-8d36-abc900f24178",
    "https://omny.mc.tritondigital.com/OMNY_STORYQUEST_PODCAST_P/media/d/clips/289ceca7-bef3-48af-9f74-a4ba0095cab1/e50c88c5-ba65-4dda-97b5-abc900f1c59d/377f4af6-132b-4e4c-897a-b50400f8f5e9/audio.mp3?utm_source=Podcast&in_playlist=37b81d29-f765-456d-8d36-abc900f24178",
    "https://omny.mc.tritondigital.com/OMNY_STORYQUEST_PODCAST_P/media/d/clips/289ceca7-bef3-48af-9f74-a4ba0095cab1/e50c88c5-ba65-4dda-97b5-abc900f1c59d/65525747-5f26-4f00-be2a-b4d300b938de/audio.mp3?utm_source=Podcast&in_playlist=37b81d29-f765-456d-8d36-abc900f24178",
};

constexpr size_t CacheBytes = 256 * 1024;
constexpr size_t PrebufferBytes = 96 * 1024;
constexpr size_t MaxEpisodeBytes = 40 * 1024 * 1024;
constexpr char Tag[] = "StoryQuest";
enum class State { Buffering, Playing, Retry, Unavailable };
std::atomic<State> state{State::Buffering};
std::atomic<bool> enabled{false}, alarm{false}, handoff{false};
std::atomic<unsigned> generation{0};
std::atomic<TickType_t> request_time{0}, foreground_tick{0};
std::mutex controls, speaker;
TaskHandle_t worker = nullptr;
TaskHandle_t network_worker = nullptr;
std::vector<std::string> episode_urls = BuiltInEpisodes;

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
    uint8_t input[8192];
    int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    std::vector<int16_t> mono;
    int buffered = 0;
    int phase = 0;
    int64_t weighted_sum = 0;
    unsigned skipped = 0;
    bool heard = false;
    int sample_rate = 0;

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
        if (sample_rate != info.hz) {
            sample_rate = info.hz;
            phase = 0;
            weighted_sum = 0;
        }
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
        while (Active(session)) {
            {
                std::lock_guard<std::mutex> lock(speaker);
                if (CanPlay(session)) {
                    if (!heard) ESP_LOGI(Tag, "MP3 %d Hz, %d channel(s)", info.hz, info.channels);
                    heard = true;
                    state = State::Playing;
                    codec->OutputData(mono);
                    return true;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        return false;
    }
};

struct Episode {
    Episode(std::string url, unsigned session) : url(std::move(url)), session(session) {}
    ~Episode() { if (queue) vStreamBufferDelete(queue); }

    bool Init() {
        // ESP-IDF static stream buffers use one byte to distinguish empty and full.
        memory.reset(static_cast<uint8_t*>(
            heap_caps_malloc(CacheBytes + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
        if (!memory) return false;
        queue = xStreamBufferCreateStatic(CacheBytes + 1, 1, memory.get(), &storage);
        return queue != nullptr;
    }

    bool Continue() const { return Active(session) && !cancelled; }

    std::string url;
    const unsigned session;
    std::unique_ptr<uint8_t, decltype(&free)> memory{nullptr, free};
    StaticStreamBuffer_t storage{};
    StreamBufferHandle_t queue = nullptr;
    std::atomic<bool> cancelled{false}, finished{false}, complete{false};
    size_t downloaded = 0;
    std::string etag;
};

struct Headers { std::string location, type, range, etag; };
esp_err_t Header(esp_http_client_event_t* e) {
    if (e->event_id != HTTP_EVENT_ON_HEADER || !e->header_key || !e->header_value) return ESP_OK;
    auto& h = *static_cast<Headers*>(e->user_data);
    if (!strcasecmp(e->header_key, "Location")) h.location = e->header_value;
    if (!strcasecmp(e->header_key, "Content-Type")) h.type = e->header_value;
    if (!strcasecmp(e->header_key, "Content-Range")) h.range = e->header_value;
    if (!strcasecmp(e->header_key, "ETag")) h.etag = e->header_value;
    return ESP_OK;
}

bool Https(const std::string& url) {
    return url.size() > 8 && url.size() <= 3072 && url.compare(0, 8, "https://") == 0 &&
           url.find_first_of(" \r\n\t") == std::string::npos;
}

bool Download(Episode& episode) {
    auto packet = std::make_unique<uint8_t[]>(4096);
    for (int hop = 0; hop <= 6 && episode.Continue(); ++hop) {
        Headers headers;
        esp_http_client_config_t config{};
        config.url = episode.url.c_str();
        config.timeout_ms = 7000;
        config.disable_auto_redirect = true;
        config.crt_bundle_attach = esp_crt_bundle_attach;
        config.event_handler = Header;
        config.user_data = &headers;
        config.user_agent = "CoolKitDesktop/StoryQuestPodcast";
        config.buffer_size = 4096;
        auto raw = esp_http_client_init(&config);
        if (!raw) return false;
        std::unique_ptr<std::remove_pointer_t<esp_http_client_handle_t>,
                        decltype(&esp_http_client_cleanup)> client(raw, esp_http_client_cleanup);
        esp_http_client_set_header(raw, "Accept-Encoding", "identity");
        if (episode.downloaded) {
            const std::string range = "bytes=" + std::to_string(episode.downloaded) + "-";
            esp_http_client_set_header(raw, "Range", range.c_str());
            if (!episode.etag.empty()) esp_http_client_set_header(raw, "If-Range", episode.etag.c_str());
        }
        if (esp_http_client_open(raw, 0) != ESP_OK) return false;
        if (esp_http_client_fetch_headers(raw) < 0) return false;
        const int status = esp_http_client_get_status_code(raw);
        if (status >= 300 && status < 400 && Https(headers.location)) {
            episode.url = std::move(headers.location);
            continue;
        }
        const int64_t length = esp_http_client_get_content_length(raw);
        size_t remaining = length > 0 && length <= static_cast<int64_t>(MaxEpisodeBytes) ? static_cast<size_t>(length) : 0;
        if (episode.downloaded) {
            unsigned long start = 0, end = 0, total = 0;
            if (status != 206 || sscanf(headers.range.c_str(), "bytes %lu-%lu/%lu", &start, &end, &total) != 3 ||
                start != episode.downloaded || start >= total || end != total - 1 || total > MaxEpisodeBytes ||
                remaining != total - start || (!episode.etag.empty() && headers.etag != episode.etag)) {
                ESP_LOGW(Tag, "Episode resume rejected (HTTP %d)", status);
                return false;
            }
        } else if (status != 200 || !remaining || strncasecmp(headers.type.c_str(), "audio/mpeg", 10)) {
            ESP_LOGW(Tag, "Episode source returned HTTP %d (%.40s)", status, headers.type.c_str());
            return false;
        } else {
            episode.etag = std::move(headers.etag);
        }
        while (remaining && episode.Continue()) {
            const int n = esp_http_client_read(raw, reinterpret_cast<char*>(packet.get()),
                                              std::min<size_t>(4096, remaining));
            if (n <= 0 || static_cast<size_t>(n) > remaining) return false;
            size_t sent = 0;
            while (sent < static_cast<size_t>(n) && episode.Continue()) {
                const size_t count = xStreamBufferSend(episode.queue, packet.get() + sent, n - sent, pdMS_TO_TICKS(100));
                episode.downloaded += count;
                sent += count;
            }
            remaining -= sent;
        }
        return remaining == 0 && esp_http_client_is_complete_data_received(raw);
    }
    return false;
}

std::atomic<Episode*> network_job{nullptr};

void NetworkLoop(void*) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        auto* episode = network_job.load();
        if (!episode) continue;
        for (int attempt = 0; attempt < 3 && episode->Continue(); ++attempt) {
            if (Download(*episode)) {
                episode->complete = true;
                break;
            }
            if (episode->Continue()) {
                ESP_LOGW(Tag, "Episode download interrupted after %zu bytes", episode->downloaded);
                vTaskDelay(pdMS_TO_TICKS(500));
            }
        }
        network_job = nullptr;
        episode->finished = true;
    }
}

bool PlayEpisode(const std::string& url, unsigned session) {
    Episode episode(url, session);
    if (!episode.Init()) return false;
    network_job = &episode;
    xTaskNotifyGive(network_worker);
    auto stream = std::make_unique<Stream>();
    mp3dec_init(&stream->decoder);
    auto codec = Board::GetInstance().GetAudioCodec();
    bool buffered = false;
    bool checked_header = false;
    size_t skip_tag = 0;

    state = State::Buffering;
    while (Active(session)) {
        const size_t queued = xStreamBufferBytesAvailable(episode.queue);
        if (!buffered && queued + stream->buffered < PrebufferBytes && !episode.finished) {
            vTaskDelay(pdMS_TO_TICKS(30));
            continue;
        }
        if (!CanPlay(session)) {
            vTaskDelay(pdMS_TO_TICKS(30));
            continue;
        }
        buffered = true;
        size_t n = xStreamBufferReceive(episode.queue, stream->input + stream->buffered,
                                       sizeof(stream->input) - stream->buffered, 0);
        stream->buffered += n;
        if (!checked_header && stream->buffered >= 10) {
            checked_header = true;
            if (memcmp(stream->input, "ID3", 3) == 0) {
                skip_tag = 10 + ((stream->input[6] & 127) << 21) + ((stream->input[7] & 127) << 14) +
                    ((stream->input[8] & 127) << 7) + (stream->input[9] & 127);
                if (stream->input[3] == 4 && (stream->input[5] & 16)) skip_tag += 10;
            }
        }
        if (skip_tag) {
            const size_t consume = std::min(skip_tag, static_cast<size_t>(stream->buffered));
            skip_tag -= consume;
            stream->buffered -= consume;
            memmove(stream->input, stream->input + consume, stream->buffered);
        }
        if (stream->buffered >= 2048 || (episode.finished && stream->buffered)) {
            if (!stream->Frame(session, codec)) break;
        } else if (episode.finished) {
            break;
        } else {
            buffered = false;
            state = State::Buffering;
        }
    }
    episode.cancelled = true;
    while (!episode.finished) vTaskDelay(pdMS_TO_TICKS(30));
    return episode.complete && stream->heard;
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
        std::vector<std::string> episodes;
        {
            std::lock_guard<std::mutex> lock(controls);
            episodes = episode_urls;
        }
        bool played = false;
        for (const auto& url : episodes) {
            if (!Active(session)) break;
            if (PlayEpisode(url, session)) {
                played = true;
            } else if (Active(session)) {
                state = State::Retry;
                vTaskDelay(pdMS_TO_TICKS(1250));
            }
        }
        if (!Active(session)) continue;
        if (!played) {
            state = State::Unavailable;
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10000));
        } else {
            std::lock_guard<std::mutex> lock(controls);
            if (session == generation) enabled = false;
        }
    }
}
} // namespace

void UpdateEpisodes(std::vector<std::string> urls) {
    urls.erase(std::remove_if(urls.begin(), urls.end(), [](const auto& url) {
        return !Https(url) || url.size() > 512;
    }), urls.end());
    if (urls.empty() || urls.size() > 16) return;
    std::lock_guard<std::mutex> lock(controls);
    episode_urls = std::move(urls);
}

bool Enabled() { return enabled.load(); }
bool TakeVoiceHandoff() { return handoff.exchange(false) && Enabled(); }
void SetAlarm(bool ringing) { alarm = ringing; }
const char* Status() {
    switch (state.load()) {
    case State::Playing: return "正在播放";
    case State::Retry: return "正在切换下一集";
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
        ESP_LOGI(Tag, "Podcast %s", on ? "on" : "off");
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
        "用户说播放英文故事、听英文故事电台或 Story Quest 时调用，播放 Fun Kids 官方英文故事播客。",
        PropertyList(), [](const PropertyList&) -> ReturnValue {
            if (!SetEnabled(true, true)) throw std::runtime_error("无法启动电台");
            return std::string("准备连接英文故事电台");
        });
    mcp.AddTool("self.radio.stop",
        "关闭或停止正在播放的英文故事电台。", PropertyList(),
        [](const PropertyList&) -> ReturnValue { SetEnabled(false); return true; });
}
} // namespace StoryRadio

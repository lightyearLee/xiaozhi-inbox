#include "desktop_ota.h"

#include <cJSON.h>
#include <esp_app_desc.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <mbedtls/base64.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>

#include <esp_heap_caps.h>
#include <nvs.h>
#include <algorithm>
#include <new>
#include <array>
#include <atomic>
#include <charconv>
#include <cstring>
#include <memory>
#include <mutex>
#include <string_view>
#include <strings.h>
#include <type_traits>

extern const unsigned char ota_public_start[] asm("_binary_ota_public_pem_start");
extern const unsigned char ota_public_end[] asm("_binary_ota_public_pem_end");

namespace DesktopOta {
namespace {
constexpr char Tag[] = "DesktopOTA";
struct ManifestSource {
    const char* name;
    const char* url;
    const char* accept;
};

constexpr ManifestSource ManifestSources[] = {
    {"GitHub API", "https://api.github.com/repos/lightyearLee/xiaozhi-inbox/contents/xiaozhi/firmware.json?ref=main",
     "application/vnd.github.raw+json"},
    {"GitHub Raw", "https://raw.githubusercontent.com/lightyearLee/xiaozhi-inbox/main/xiaozhi/firmware.json",
     "application/json"},
};
constexpr char ReleaseBase[] = "https://github.com/lightyearLee/xiaozhi-inbox/releases/download/coolkit-ota-";
constexpr char AssetApiBase[] = "https://api.github.com/repos/lightyearLee/xiaozhi-inbox/releases/assets/";
constexpr std::string_view VersionPrefix = "1.7.4-desktop.";
constexpr size_t SlotSize = 0x600000;

struct Manifest {
    std::string version;
    std::string sha;
    size_t bytes = 0;
    std::string asset_id;
};

using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
std::mutex mutex;
Manifest candidate;
Status status;
std::atomic<bool> installing{false};
esp_timer_handle_t boot_check = nullptr;

int Revision(std::string_view version) {
    if (version.substr(0, VersionPrefix.size()) != VersionPrefix) return -1;
    version.remove_prefix(VersionPrefix.size());
    if (version.empty() || version.front() == '0') return -1;
    int number = 0;
    const auto [end, error] = std::from_chars(version.data(), version.data() + version.size(), number);
    return error == std::errc{} && end == version.data() + version.size() && number > 0 ? number : -1;
}

const char* Field(const cJSON* object, const char* name) {
    const auto* field = cJSON_GetObjectItemCaseSensitive(object, name);
    return cJSON_IsString(field) ? field->valuestring : "";
}

bool VerifyManifest(const std::string& envelope, Manifest& manifest) {
    Json json(cJSON_ParseWithOpts(envelope.c_str(), nullptr, true), cJSON_Delete);
    const auto* payload = Field(json.get(), "payload");
    const auto* signature = Field(json.get(), "signature");
    std::array<unsigned char, 513> plain{};
    std::array<unsigned char, 96> sig{};
    size_t plain_size = 0, sig_size = 0;
    if (mbedtls_base64_decode(plain.data(), plain.size() - 1, &plain_size,
            reinterpret_cast<const unsigned char*>(payload), strlen(payload)) ||
        mbedtls_base64_decode(sig.data(), sig.size(), &sig_size,
            reinterpret_cast<const unsigned char*>(signature), strlen(signature)) ||
        plain_size == 0 || sig_size == 0 || memchr(plain.data(), 0, plain_size)) return false;

    std::array<unsigned char, 32> hash{};
    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    const bool verified = mbedtls_sha256(plain.data(), plain_size, hash.data(), 0) == 0 &&
        mbedtls_pk_parse_public_key(&key, ota_public_start, ota_public_end - ota_public_start) == 0 &&
        mbedtls_pk_verify(&key, MBEDTLS_MD_SHA256, hash.data(), hash.size(), sig.data(), sig_size) == 0;
    mbedtls_pk_free(&key);
    if (!verified) return false;

    Json body(cJSON_ParseWithOpts(reinterpret_cast<const char*>(plain.data()), nullptr, true), cJSON_Delete);
    const auto* size = cJSON_GetObjectItemCaseSensitive(body.get(), "bytes");
    if (strcmp(Field(body.get(), "board"), "coolkit-xz-02") ||
        !cJSON_IsNumber(size) || size->valuedouble != size->valueint ||
        size->valueint < 1024 || size->valueint > SlotSize) return false;
    manifest = {Field(body.get(), "version"), Field(body.get(), "sha256"), static_cast<size_t>(size->valueint),
                Field(body.get(), "asset_id")};
    const auto* asset_id = cJSON_GetObjectItemCaseSensitive(body.get(), "asset_id");
    if (asset_id && (!cJSON_IsString(asset_id) || manifest.asset_id.empty() ||
        manifest.asset_id.size() > 20 || manifest.asset_id.front() == '0' ||
        manifest.asset_id.find_first_not_of("0123456789") != std::string::npos)) return false;
    return Revision(manifest.version) > 0 && manifest.sha.size() == 64 &&
           manifest.sha.find_first_not_of("0123456789abcdef") == std::string::npos;
}

esp_err_t CollectManifest(esp_http_client_event_t* event) {
    if (event->event_id != HTTP_EVENT_ON_DATA) return ESP_OK;
    // Leave space for a signed envelope without allocating based on server headers.
    auto& response = *static_cast<std::string*>(event->user_data);
    if (response.size() > 2048) return ESP_FAIL;
    if (event->data_len < 0 || static_cast<size_t>(event->data_len) > 2048 - response.size()) {
        response.resize(2049);
        return ESP_FAIL;
    }
    response.append(static_cast<const char*>(event->data), event->data_len);
    return ESP_OK;
}

enum class FetchResult { Verified, Unavailable, Missing, Invalid };

FetchResult FetchManifest(const ManifestSource& source, Manifest& manifest) {
    std::string response;
    const esp_http_client_config_t config = {
        .url = source.url,
        .user_agent = "CoolKitDesktop-OTA/1.0",
        .timeout_ms = 12000,
        .disable_auto_redirect = true,
        .event_handler = CollectManifest,
        .buffer_size = 2048,
        .user_data = &response,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    auto client = esp_http_client_init(&config);
    if (!client) {
        ESP_LOGW(Tag, "%s manifest: cannot allocate HTTP client", source.name);
        return FetchResult::Unavailable;
    }
    esp_http_client_set_header(client, "Accept", source.accept);
    esp_http_client_set_header(client, "Accept-Encoding", "identity");
    const auto err = esp_http_client_perform(client);
    const int http = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK || (http != 200 && http != 404)) {
        ESP_LOGW(Tag, "%s manifest: %s, HTTP %d", source.name, esp_err_to_name(err), http);
        return FetchResult::Unavailable;
    }
    if (http == 404) return FetchResult::Missing;
    if (response.size() > 2048 || !VerifyManifest(response, manifest)) {
        ESP_LOGW(Tag, "%s manifest signature or contents invalid", source.name);
        return FetchResult::Invalid;
    }
    ESP_LOGI(Tag, "%s manifest verified: %s", source.name, manifest.version.c_str());
    return FetchResult::Verified;
}

void CheckManifest() {
    const int running = Revision(esp_app_get_description()->version);
    Manifest manifest;
    bool verified = false, invalid = false, unavailable = false, ready = false;
    for (const auto& source : ManifestSources) {
        switch (FetchManifest(source, manifest)) {
        case FetchResult::Verified:
            verified = true;
            ready = Revision(manifest.version) > running;
            break;
        case FetchResult::Invalid:
            invalid = true;
            break;
        case FetchResult::Unavailable:
            unavailable = true;
            break;
        case FetchResult::Missing:
            break;
        }
        // A reachable endpoint can briefly serve a cached older manifest.
        if (ready) break;
    }

    std::string message;
    if (ready) message = "发现新版\n" + manifest.version;
    else if (verified) message = "已是最新版";
    else if (invalid) message = "版本签名无效";
    else if (unavailable) message = "更新源连接失败";
    else message = "暂无可用更新";

    std::lock_guard<std::mutex> lock(mutex);
    if (ready) candidate = std::move(manifest);
    status = {std::move(message), ready, false};
}

std::string Hex(const unsigned char* digest) {
    constexpr char Digits[] = "0123456789abcdef";
    std::string hex(64, '0');
    for (size_t i = 0; i < 32; ++i) {
        hex[2*i] = Digits[digest[i] >> 4];
        hex[2*i+1] = Digits[digest[i] & 15];
    }
    return hex;
}

esp_err_t WriteFirmware(const Manifest& manifest, const esp_partition_t* target,
                        esp_http_client_handle_t client) {
    if (esp_http_client_get_content_length(client) != static_cast<int64_t>(manifest.bytes))
        return ESP_ERR_INVALID_SIZE;
    auto buffer = std::make_unique<char[]>(4096);
    // Verify the exact image before selecting it for boot. A partial write stays inactive.
    esp_ota_handle_t handle;
    auto err = esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (err != ESP_OK) return err;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    if (mbedtls_sha256_starts(&sha, 0) != 0) err = ESP_FAIL;

    const int64_t deadline = esp_timer_get_time() + 300LL * 1000000;
    size_t done = 0;
    unsigned previous_percent = 101;
    while (err == ESP_OK && done < manifest.bytes && esp_timer_get_time() < deadline) {
        const int n = esp_http_client_read(client, buffer.get(), 4096);
        if (n <= 0 || static_cast<size_t>(n) > manifest.bytes - done ||
            mbedtls_sha256_update(&sha, reinterpret_cast<const unsigned char*>(buffer.get()), n) != 0) {
            err = ESP_FAIL;
            break;
        }
        err = esp_ota_write(handle, buffer.get(), n);
        done += n;
        const unsigned percent = 100 * done / manifest.bytes;
        if (percent != previous_percent) {
            std::lock_guard<std::mutex> lock(mutex);
            status.message = "更新中 " + std::to_string(percent) + "%";
            previous_percent = percent;
        }
    }
    std::array<unsigned char, 32> digest{};
    if (err == ESP_OK && (done != manifest.bytes || !esp_http_client_is_complete_data_received(client) ||
        mbedtls_sha256_finish(&sha, digest.data()) != 0 || Hex(digest.data()) != manifest.sha))
        err = ESP_ERR_INVALID_CRC;
    mbedtls_sha256_free(&sha);
    if (err != ESP_OK) {
        esp_ota_abort(handle);
        return err;
    }
    err = esp_ota_end(handle);
    if (err != ESP_OK) return err;
    esp_app_desc_t desc{};
    err = esp_ota_get_partition_description(target, &desc);
    if (err != ESP_OK) return err;
    if (strnlen(desc.version, sizeof(desc.version)) != manifest.version.size() ||
        strncmp(desc.version, manifest.version.c_str(), sizeof(desc.version)) ||
        strncmp(desc.project_name, "xiaozhi", sizeof(desc.project_name)))
        return ESP_ERR_INVALID_ARG;
    return esp_ota_set_boot_partition(target);
}

esp_err_t CaptureRedirect(esp_http_client_event_t* event) {
    if (event->event_id != HTTP_EVENT_ON_HEADER || !event->header_key || !event->header_value ||
        strcasecmp(event->header_key, "Location") != 0) return ESP_OK;

    const std::string_view value(event->header_value);
    auto& redirect = *static_cast<std::string*>(event->user_data);
    if (value.size() < 9 || value.size() > 3072 || value.substr(0, 8) != "https://") return ESP_OK;
    for (const unsigned char c : value) {
        if (c <= 32 || c >= 127) return ESP_OK;
    }
    redirect = value;
    return ESP_OK;
}

esp_err_t DownloadFrom(const Manifest& manifest, const esp_partition_t* target, std::string url,
                       bool asset_api) {
    const char* source = asset_api ? "GitHub asset API" : "GitHub Releases";
    for (int hop = 0; hop < 4; ++hop) {
        std::string redirect;
        const esp_http_client_config_t config = {
            .url = url.c_str(),
            .user_agent = "CoolKitDesktop-OTA/1.0",
            .timeout_ms = 15000,
            .disable_auto_redirect = true,
            .event_handler = CaptureRedirect,
            .buffer_size = 4096,
            // The full signed CDN request line must fit in the separate TX buffer.
            .buffer_size_tx = 4096,
            .user_data = &redirect,
            .crt_bundle_attach = esp_crt_bundle_attach,
        };
        auto raw = esp_http_client_init(&config);
        if (!raw) return ESP_ERR_NO_MEM;
        std::unique_ptr<std::remove_pointer_t<esp_http_client_handle_t>, decltype(&esp_http_client_cleanup)>
            client(raw, esp_http_client_cleanup);
        esp_http_client_set_header(raw, "Accept-Encoding", "identity");
        if (asset_api && hop == 0) esp_http_client_set_header(raw, "Accept", "application/octet-stream");

        const auto err = esp_http_client_open(raw, 0);
        if (err != ESP_OK) {
            ESP_LOGW(Tag, "%s connection, hop %d: %s", source, hop, esp_err_to_name(err));
            return err;
        }
        if (esp_http_client_fetch_headers(raw) < 0) {
            ESP_LOGW(Tag, "%s response headers, hop %d", source, hop);
            return ESP_ERR_HTTP_FETCH_HEADER;
        }
        const int code = esp_http_client_get_status_code(raw);
        if (code == 200) return WriteFirmware(manifest, target, raw);
        if (redirect.empty() || (code != 301 && code != 302 && code != 303 && code != 307 && code != 308)) {
            ESP_LOGW(Tag, "%s response, hop %d: HTTP %d", source, hop, code);
            return ESP_FAIL;
        }
        url = std::move(redirect);
    }
    return ESP_ERR_HTTP_MAX_REDIRECT;
}

// These files live in a tag derived from the signed target digest. Contents API
// serves them directly, independently of the Releases asset CDN.
constexpr size_t PartSize = 256 * 1024;
constexpr size_t PatchLimit = 1024 * 1024;
using Psram = std::unique_ptr<uint8_t, decltype(&free)>;

void Progress(const std::string& value) {
    std::lock_guard<std::mutex> lock(mutex);
    status.message = value;
}

unsigned ElapsedMs(int64_t start_us) {
    return static_cast<unsigned>((esp_timer_get_time() - start_us) / 1000);
}

enum class FileResult { Ok, Missing, Interrupted };

struct FileSource {
    const char* name;
    const char* base;
    bool use_ref_query;
};

constexpr FileSource FileSources[] = {
    {"jsDelivr", "https://cdn.jsdelivr.net/gh/lightyearLee/xiaozhi-inbox@", false},
    {"GitHub API", "https://api.github.com/repos/lightyearLee/xiaozhi-inbox/contents/", true},
    {"GitHub Raw", "https://raw.githubusercontent.com/lightyearLee/xiaozhi-inbox/", false},
};
constexpr size_t FileSourceCount = sizeof(FileSources) / sizeof(FileSources[0]);

FileResult FetchFile(const Manifest& manifest, const std::string& file, const FileSource& source,
                     uint8_t* output, size_t capacity, size_t& used, size_t committed = 0) {
    const std::string tag = "coolkit-files-" + manifest.sha.substr(0, 16);
    const std::string url = std::string(source.base) +
        (source.use_ref_query ? file + "?ref=" + tag : tag + "/" + file);
    esp_http_client_config_t config{};
    config.url = url.c_str();
    config.user_agent = "CoolKitDesktop-OTA/2.0";
    config.timeout_ms = 12000;
    config.buffer_size = 8192;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    auto raw = esp_http_client_init(&config);
    if (!raw) return FileResult::Interrupted;
    std::unique_ptr<std::remove_pointer_t<esp_http_client_handle_t>, decltype(&esp_http_client_cleanup)>
        client(raw, esp_http_client_cleanup);
    esp_http_client_set_header(raw, "Accept", "application/vnd.github.raw+json");
    esp_http_client_set_header(raw, "Accept-Encoding", "identity");
    if (esp_http_client_open(raw, 0) != ESP_OK || esp_http_client_fetch_headers(raw) < 0)
        return FileResult::Interrupted;
    const int http = esp_http_client_get_status_code(raw);
    if (http == 404) return FileResult::Missing;
    if (http != 200 || esp_http_client_get_content_length(raw) > static_cast<int64_t>(capacity))
        return FileResult::Interrupted;
    const bool patch = file.compare(0, 5, "from-") == 0;
    const auto start_us = esp_timer_get_time();
    auto last_report = start_us;
    used = 0;
    while (used < capacity) {
        const int n = esp_http_client_read(raw, reinterpret_cast<char*>(output + used),
                                           std::min<size_t>(8192, capacity - used));
        if (n <= 0) break;
        used += n;
        const auto now = esp_timer_get_time();
        if (now - last_report >= 1000000) {
            const size_t rate = uint64_t(used) * 1000000 / (now - start_us) / 1024;
            const auto amount = patch ? std::to_string(used / 1024) + " KiB" :
                std::to_string(committed * 100 / manifest.bytes) + "%";
            Progress(std::string(patch ? "差分 " : "分块 ") + amount + "\n" + std::to_string(rate) + " KiB/s");
            last_report = now;
        }
        if (esp_http_client_is_complete_data_received(raw)) break;
    }
    // A chunked response may still have the final zero-length chunk to consume.
    char extra;
    if (used == capacity && !esp_http_client_is_complete_data_received(raw) &&
        esp_http_client_read(raw, &extra, 1) != 0) return FileResult::Interrupted;
    if (!used || !esp_http_client_is_complete_data_received(raw)) {
        ESP_LOGW(Tag, "%s interrupted %s after %u bytes", source.name, file.c_str(), unsigned(used));
        return FileResult::Interrupted;
    }
    ESP_LOGI(Tag, "%s fetched %s: %u bytes in %u ms", source.name, file.c_str(),
             unsigned(used), ElapsedMs(start_us));
    return FileResult::Ok;
}

class ImageWriter {
public:
    ImageWriter(const Manifest& manifest, const esp_partition_t* target, size_t offset = 0)
        : manifest_(manifest), target_(target), done_(offset) {}
    ~ImageWriter() { if (open_) esp_ota_abort(handle_); }
    esp_err_t Append(const uint8_t* data, size_t size) {
        if (size > manifest_.bytes - done_) return ESP_ERR_INVALID_SIZE;
        if (!open_) {
            const auto err = done_ ? esp_ota_resume(target_, OTA_WITH_SEQUENTIAL_WRITES, done_, &handle_)
                                   : esp_ota_begin(target_, OTA_WITH_SEQUENTIAL_WRITES, &handle_);
            if (err != ESP_OK) return err;
            open_ = true;
        }
        const auto err = esp_ota_write(handle_, data, size);
        if (err == ESP_OK) {
            done_ += size;
            unsigned percent = 100 * done_ / manifest_.bytes;
            if (percent != last_) {
                Progress("更新中 " + std::to_string(percent) + "%");
                last_ = percent;
            }
        }
        return err;
    }
    esp_err_t Finish() {
        if (done_ != manifest_.bytes || !open_) return ESP_ERR_INVALID_SIZE;
        open_ = false;
        auto err = esp_ota_end(handle_);
        if (err != ESP_OK) return err;
        // Hash exactly the signed application length from flash before selecting it.
        mbedtls_sha256_context sha;
        mbedtls_sha256_init(&sha);
        std::array<unsigned char, 32> digest{};
        std::unique_ptr<uint8_t[]> buffer(new(std::nothrow) uint8_t[8192]);
        if (!buffer || mbedtls_sha256_starts(&sha, 0) != 0) err = ESP_FAIL;
        for (size_t pos = 0; err == ESP_OK && pos < done_; pos += 8192) {
            size_t n = std::min<size_t>(8192, done_ - pos);
            err = esp_partition_read(target_, pos, buffer.get(), n);
            if (err == ESP_OK && mbedtls_sha256_update(&sha, buffer.get(), n)) err = ESP_FAIL;
        }
        if (err == ESP_OK && (mbedtls_sha256_finish(&sha, digest.data()) || Hex(digest.data()) != manifest_.sha))
            err = ESP_ERR_INVALID_CRC;
        mbedtls_sha256_free(&sha);
        if (err != ESP_OK) return err;
        esp_app_desc_t desc{};
        err = esp_ota_get_partition_description(target_, &desc);
        if (err != ESP_OK) return err;
        if (strnlen(desc.version, sizeof(desc.version)) != manifest_.version.size() ||
            strncmp(desc.version, manifest_.version.c_str(), sizeof(desc.version)) ||
            strncmp(desc.project_name, "xiaozhi", sizeof(desc.project_name))) return ESP_ERR_INVALID_ARG;
        return esp_ota_set_boot_partition(target_);
    }
private:
    const Manifest& manifest_;
    const esp_partition_t* target_;
    esp_ota_handle_t handle_{};
    bool open_ = false;
    size_t done_ = 0;
    unsigned last_ = 101;
};

uint32_t Read32(const uint8_t* data) {
    uint32_t value;
    memcpy(&value, data, sizeof(value)); // ESP32-S3 is little-endian.
    return value;
}

esp_err_t ApplyPatch(const uint8_t* patch, size_t size, const Manifest& manifest,
                     const esp_partition_t* target) {
    if (size < 8 || memcmp(patch, "XZP1", 4) || Read32(patch + 4) != manifest.bytes)
        return ESP_ERR_INVALID_SIZE;
    const auto* base = esp_ota_get_running_partition();
    if (!base) return ESP_FAIL;
    const auto started_us = esp_timer_get_time();
    ImageWriter writer(manifest, target);
    // Both OTA slots start on 64 KiB boundaries. Give the flash driver full
    // aligned batches so it can issue a block erase for each batch.
    constexpr size_t batch = 64 * 1024;
    Psram buffer(static_cast<uint8_t*>(heap_caps_malloc(batch, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), free);
    if (!buffer) return ESP_ERR_NO_MEM;
    const void* mapped = nullptr;
    esp_partition_mmap_handle_t mapping{};
    if (esp_partition_mmap(base, 0, base->size, ESP_PARTITION_MMAP_DATA, &mapped, &mapping) != ESP_OK)
        mapped = nullptr;
    const auto release_mapping = [mapping](const uint8_t*) { esp_partition_munmap(mapping); };
    std::unique_ptr<const uint8_t, decltype(release_mapping)> mapped_base(
        static_cast<const uint8_t*>(mapped), release_mapping);

    size_t filled = 0, produced = 0;
    for (size_t pos = 8; pos < size;) {
        const auto op = patch[pos++];
        if (size - pos < 4) return ESP_ERR_INVALID_SIZE;
        uint32_t length = Read32(patch + pos);
        pos += 4;
        size_t offset = 0;
        if (op == 1) {
            offset = length;
            if (size - pos < 4) return ESP_ERR_INVALID_SIZE;
            length = Read32(patch + pos);
            pos += 4;
            if (offset > base->size || length > base->size - offset) return ESP_ERR_INVALID_SIZE;
        } else if (op == 2 && length <= size - pos) {
            offset = pos;
            pos += length;
        } else return ESP_ERR_INVALID_SIZE;
        if (!length || length > manifest.bytes - produced) return ESP_ERR_INVALID_SIZE;
        produced += length;
        while (length) {
            const auto n = std::min<size_t>(length, batch - filled);
            auto* out = buffer.get() + filled;
            if (op == 2) {
                memcpy(out, patch + offset, n);
            } else if (mapped_base) {
                memcpy(out, mapped_base.get() + offset, n);
            } else {
                const auto err = esp_partition_read(base, offset, out, n);
                if (err != ESP_OK) return err;
            }
            filled += n;
            if (filled == batch) {
                auto err = writer.Append(buffer.get(), filled);
                if (err != ESP_OK) return err;
                filled = 0;
            }
            offset += n;
            length -= n;
        }
    }
    if (filled) {
        const auto err = writer.Append(buffer.get(), filled);
        if (err != ESP_OK) return err;
    }
    mapped_base.reset();
    ESP_LOGI(Tag, "Patched image written in %u ms", ElapsedMs(started_us));
    const auto verify_us = esp_timer_get_time();
    const auto err = writer.Finish();
    if (err == ESP_OK) ESP_LOGI(Tag, "Patched image verified in %u ms", ElapsedMs(verify_us));
    return err;
}

// One atomic NVS blob binds a completed, sector-aligned prefix to the image and slot.
struct ResumePoint {
    char digest[65]{};
    uint32_t slot = 0, offset = 0;
};

void SavePoint(const Manifest& manifest, uint32_t slot, uint32_t offset) {
    nvs_handle_t nvs;
    if (nvs_open_from_partition("deskstore", "desktop_ota", NVS_READWRITE, &nvs) != ESP_OK) return;
    ResumePoint point{};
    memcpy(point.digest, manifest.sha.c_str(), sizeof(point.digest));
    point.slot = slot;
    point.offset = offset;
    auto err = offset ? nvs_set_blob(nvs, "prefix", &point, sizeof(point)) : nvs_erase_key(nvs, "prefix");
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) ESP_LOGW(Tag, "Checkpoint: %s", esp_err_to_name(err));
}

size_t LoadPoint(const Manifest& manifest, uint32_t slot) {
    nvs_handle_t nvs;
    if (nvs_open_from_partition("deskstore", "desktop_ota", NVS_READONLY, &nvs) != ESP_OK) return 0;
    ResumePoint point{};
    size_t len = sizeof(point);
    const auto err = nvs_get_blob(nvs, "prefix", &point, &len);
    nvs_close(nvs);
    if (err == ESP_OK && len == sizeof(point) && point.slot == slot &&
        !memcmp(point.digest, manifest.sha.c_str(), sizeof(point.digest)) &&
        point.offset < manifest.bytes && point.offset % PartSize == 0) return point.offset;
    if (err != ESP_ERR_NVS_NOT_FOUND) SavePoint(manifest, slot, 0);
    return 0;
}

esp_err_t DownloadParts(const Manifest& manifest, const esp_partition_t* target, size_t offset, bool& started) {
    Psram bytes(static_cast<uint8_t*>(heap_caps_malloc(PartSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), free);
    if (!bytes) return ESP_ERR_NO_MEM;
    ImageWriter writer(manifest, target, offset);
    size_t preferred_source = 0;
    for (size_t pos = offset; pos < manifest.bytes; pos += PartSize) {
        const auto file = "part-" + std::to_string(pos / PartSize) + ".bin";
        const auto required = std::min(PartSize, manifest.bytes - pos);
        bool received = false;
        size_t missing = 0;
        for (size_t attempt = 0; attempt < 2 * FileSourceCount; ++attempt) {
            size_t n = 0;
            if (attempt) Progress("重试当前块 " + std::to_string(100 * pos / manifest.bytes) + "%");
            const size_t source = (preferred_source + attempt) % FileSourceCount;
            const auto result = FetchFile(manifest, file, FileSources[source], bytes.get(), required, n, pos);
            if (result == FileResult::Ok && n == required) {
                preferred_source = source;
                received = true;
                break;
            }
            if (!pos && attempt < FileSourceCount && result == FileResult::Missing &&
                ++missing == FileSourceCount) return ESP_ERR_NOT_FOUND;
            vTaskDelay(pdMS_TO_TICKS(350 * (attempt + 1)));
        }
        if (!received) return ESP_ERR_HTTP_CONNECT;
        auto err = writer.Append(bytes.get(), required);
        if (err != ESP_OK) return err;
        started = true;
        if (pos + required < manifest.bytes) SavePoint(manifest, target->address, pos + required);
    }
    const auto err = writer.Finish();
    SavePoint(manifest, target->address, 0);
    return err;
}

esp_err_t TryPatch(const Manifest& manifest, const esp_partition_t* target) {
    Psram bytes(static_cast<uint8_t*>(heap_caps_malloc(PatchLimit, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), free);
    if (!bytes) return ESP_ERR_NO_MEM;
    const auto file = "from-" + Hex(esp_app_get_description()->app_elf_sha256) + ".xzp";
    Progress("正在获取差分包");
    for (const auto& source : FileSources) {
        size_t n = 0;
        if (FetchFile(manifest, file, source, bytes.get(), PatchLimit, n) == FileResult::Ok) {
            ESP_LOGI(Tag, "Applying %u patch bytes to reconstruct %u image bytes", unsigned(n), unsigned(manifest.bytes));
            return ApplyPatch(bytes.get(), n, manifest, target);
        }
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t Download(const Manifest& manifest) {
    const auto* target = esp_ota_get_next_update_partition(nullptr);
    if (!target || target->size != SlotSize || manifest.bytes > target->size)
        return ESP_ERR_INVALID_SIZE;

    const size_t offset = LoadPoint(manifest, target->address);
    if (!offset && TryPatch(manifest, target) == ESP_OK) return ESP_OK;
    Progress("正在分块更新");
    bool started = offset != 0;
    const auto parts = DownloadParts(manifest, target, offset, started);
    if (parts == ESP_OK || started) return parts;
    Progress("正在连接完整固件");
    if (!manifest.asset_id.empty()) {
        const auto err = DownloadFrom(manifest, target, AssetApiBase + manifest.asset_id, true);
        if (err == ESP_OK) return err;
        ESP_LOGW(Tag, "GitHub asset API failed: %s; trying GitHub Releases", esp_err_to_name(err));
        std::lock_guard<std::mutex> lock(mutex);
        status.message = "正在连接备用更新源";
    }
    return DownloadFrom(manifest, target,
                        ReleaseBase + manifest.version + "-" + manifest.sha.substr(0, 16) + "/xiaozhi.bin",
                        false);
}

void InstallFirmware() {
    Manifest manifest;
    {
        std::lock_guard<std::mutex> lock(mutex);
        manifest = candidate;
    }
    const auto started_us = esp_timer_get_time();
    const auto err = Download(manifest);
    if (err == ESP_OK) {
        ESP_LOGI(Tag, "OTA installation completed in %u ms", ElapsedMs(started_us));
        {
            std::lock_guard<std::mutex> lock(mutex);
            status.message = "校验完成，正在重启";
        }
        vTaskDelay(pdMS_TO_TICKS(1500));
        esp_restart();
    }
    ESP_LOGW(Tag, "Update failed: %s", esp_err_to_name(err));
    {
        std::lock_guard<std::mutex> lock(mutex);
        const char* message = "更新失败\n可重新检查";
        if (err == ESP_ERR_HTTP_CONNECT || err == ESP_ERR_HTTP_FETCH_HEADER) message = "下载连接失败\n可重新检查";
        else if (err == ESP_ERR_INVALID_CRC) message = "固件校验失败\n可重新检查";
        status = {message, false, false};
        installing = false;
    }
}
} // namespace

bool Installing() { return installing.load(); }

Status GetStatus() {
    std::lock_guard<std::mutex> lock(mutex);
    return status;
}

void Check() {
    std::lock_guard<std::mutex> lock(mutex);
    if (status.busy) return;
    status = {"正在检查更新", false, true};
    if (xTaskCreate([](void*) { CheckManifest(); vTaskDelete(nullptr); }, "ota-check", 8192, nullptr, 3, nullptr) != pdPASS)
        status = {"无法启动检查", false, false};
}

void Install() {
    std::lock_guard<std::mutex> lock(mutex);
    if (!status.ready || status.busy) return;
    status = {"正在连接更新源", false, true};
    installing = true;
    if (xTaskCreate([](void*) { InstallFirmware(); vTaskDelete(nullptr); }, "ota-install", 10240, nullptr, 3, nullptr) != pdPASS) {
        status = {"无法启动更新", false, false};
        installing = false;
    }
}

void StartBootCheck() {
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) != ESP_OK ||
        state != ESP_OTA_IMG_PENDING_VERIFY) return;
    const esp_timer_create_args_t args = {
        .callback = [](void*) {
            ESP_LOGE(Tag, "Updated app did not become ready; restarting into rollback");
            esp_restart();
        },
        .name = "ota-boot-check",
    };
    if (esp_timer_create(&args, &boot_check) == ESP_OK)
        esp_timer_start_once(boot_check, 180ULL * 1000000);
}

void ConfirmBoot() {
    if (!boot_check) return;
    const auto err = esp_ota_mark_app_valid_cancel_rollback();
    if (err != ESP_OK) {
        ESP_LOGE(Tag, "Cannot confirm updated app: %s", esp_err_to_name(err));
        return;
    }
    esp_timer_stop(boot_check);
    esp_timer_delete(boot_check);
    boot_check = nullptr;
    ESP_LOGI(Tag, "Updated app boot confirmed");
}
} // namespace DesktopOta

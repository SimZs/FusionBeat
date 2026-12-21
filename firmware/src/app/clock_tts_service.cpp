#include "app/clock_tts_service.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "app/event_bus.h"
#include "audio/decoder_registry.h"
#include "esp_audio_simple_dec.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"

namespace {
constexpr char kTag[] = "fusionbeat_tts";
constexpr std::time_t kValidEpoch = 1609459200; // 2021-01-01 UTC
constexpr int kTaskCore = 0;
constexpr int kTaskPriority = 2;
constexpr int kTaskStackBytes = 20 * 1024;
constexpr size_t kMaximumMp3Bytes = 128 * 1024;
constexpr size_t kInitialDecodedBytes = 32 * 1024;
constexpr size_t kMaximumNativePcmBytes = 1536 * 1024;
constexpr size_t kMaximumDecodedBlockBytes = 256 * 1024;
// Keep 1.5 seconds of compressed audio, with the old guard for unknown
// rates and a ceiling so high-rate streams never wait longer than before.
constexpr uint32_t radioReserveBytes(uint32_t bps) {
    constexpr uint32_t maximum = 96 * 1024;
    if (!bps) return maximum;
    const uint64_t bytes = (static_cast<uint64_t>(bps) * 1500 + 7999) / 8000;
    return static_cast<uint32_t>(std::clamp<uint64_t>(bytes, 16 * 1024, maximum));
}
static_assert(radioReserveBytes(0) == 98304 && radioReserveBytes(64000) == 16384);
static_assert(radioReserveBytes(128000) == 24000 && radioReserveBytes(320000) == 60000);
static_assert(radioReserveBytes(2000000) == 98304);
constexpr int64_t kReserveWaitUs = 15LL * 1000 * 1000;
constexpr int64_t kHttpDeadlineUs = 12LL * 1000 * 1000;

bool inQuietHours(uint16_t now, uint16_t from, uint16_t to) {
    if (from == to) return false;
    return from < to ? now >= from && now < to
                     : now >= from || now < to;
}

uint64_t localMinuteKey(const std::tm& local) {
    return static_cast<uint64_t>(local.tm_year + 1900) * 100000000ULL +
           static_cast<uint64_t>(local.tm_yday) * 10000ULL +
           static_cast<uint64_t>(local.tm_hour) * 100ULL +
           static_cast<uint64_t>(local.tm_min);
}

std::string urlEncode(const char* text) {
    constexpr char kHex[] = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(std::strlen(text) * 3);
    for (const unsigned char* p =
             reinterpret_cast<const unsigned char*>(text); *p; ++p) {
        const unsigned char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            encoded.push_back(static_cast<char>(c));
        } else {
            encoded.push_back('%');
            encoded.push_back(kHex[c >> 4]);
            encoded.push_back(kHex[c & 0x0f]);
        }
    }
    return encoded;
}

const char* announcementFormat(const char* language) {
    if (std::strcmp(language, "en") == 0) return "The time is %d:%02d.";
    if (std::strcmp(language, "de") == 0) return "Es ist %d Uhr %02d.";
    if (std::strcmp(language, "pl") == 0) return "Jest godzina %d:%02d.";
    if (std::strcmp(language, "nl") == 0) return "De tijd is %d:%02d.";
    if (std::strcmp(language, "fr") == 0) return "Il est %d:%02d.";
    if (std::strcmp(language, "ro") == 0) return "Este ora %d:%02d.";
    if (std::strcmp(language, "ru") == 0) return "Сейчас %d:%02d.";
    if (std::strcmp(language, "el") == 0) return "Η ώρα είναι %d:%02d.";
    return "Az idő %d:%02d.";
}

bool supportedPhraseLanguage(const char* language) {
    static constexpr const char* kLanguages[] = {
        "hu", "en", "de", "pl", "nl", "fr", "ro", "ru", "el"};
    for (const char* candidate : kLanguages) {
        if (std::strcmp(language, candidate) == 0) return true;
    }
    return false;
}

bool validLanguageCode(const char* language) {
    if (!language || !language[0] || std::strlen(language) >=
            app::kLanguageCodeCapacity) return false;
    for (const unsigned char* p =
             reinterpret_cast<const unsigned char*>(language); *p; ++p) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '-')) return false;
    }
    return true;
}
} // namespace

namespace app {

bool ClockTtsService::begin() {
    return xTaskCreatePinnedToCoreWithCaps(
               taskEntry, "clock_tts", kTaskStackBytes, this, kTaskPriority,
               nullptr, kTaskCore,
               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

void ClockTtsService::taskEntry(void* context) {
    static_cast<ClockTtsService*>(context)->run();
}

void ClockTtsService::publishState(bool active) const {
    UiEvent event{};
    event.kind = UiEventKind::ClockTtsStateChanged;
    event.clock_tts_active = active;
    post_ui(event);
}

void ClockTtsService::run() {
    while (true) {
        const bool test = test_requested_.exchange(false,
                                                   std::memory_order_acq_rel);
        const net::DeviceSettingsSnapshot snapshot = settings_.snapshot();
        const std::time_t now = std::time(nullptr);
        std::tm local{};
        const bool time_valid = now >= kValidEpoch && localtime_r(&now, &local);
        bool due = false;
        uint64_t minute_key = UINT64_MAX;

        if (time_valid) {
            minute_key = localMinuteKey(local);
            const uint16_t minute_of_day = static_cast<uint16_t>(
                local.tm_hour * 60 + local.tm_min);
            const bool quiet = snapshot.clock_tts.quiet_hours_enabled &&
                inQuietHours(minute_of_day,
                             snapshot.clock_tts.quiet_from_minutes,
                             snapshot.clock_tts.quiet_to_minutes);
            due = snapshot.clock_tts.enabled && !quiet && local.tm_sec < 6 &&
                  minute_of_day % snapshot.clock_tts.interval_minutes == 0 &&
                  minute_key != last_announced_minute_;
        }

        if ((test || due) && time_valid &&
            !suspended_.load(std::memory_order_acquire) &&
            !output_.speechActive()) {
            // Claim a scheduled minute before network work begins. A temporary
            // failure is logged but is not retried repeatedly throughout the
            // same minute, which protects the active stream from request storms.
            if (due) last_announced_minute_ = minute_key;
            publishState(true);
            const bool worked = announce(snapshot.clock_tts, local);
            if (!worked) {
                ESP_LOGW(kTag, "%s announcement failed",
                         test ? "test" : "scheduled");
                publishState(false);
            } else {
                while (output_.speechActive()) vTaskDelay(pdMS_TO_TICKS(50));
                publishState(false);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

bool ClockTtsService::waitForNetworkReserve() const {
    if (!wifi_.connected()) return false;
    if (!radio_.active()) return true;
    const int64_t deadline = esp_timer_get_time() + kReserveWaitUs;
    while (wifi_.connected() && radio_.active()) {
        const uint32_t bps = radio_.streamBitrateBps();
        const uint32_t required = radioReserveBytes(bps);
        const uint32_t reserve = radio_.networkBufferedBytes();
        if (reserve >= required) {
            ESP_LOGI(kTag, "announcement ready: reserve=%lu/%lu bytes bitrate=%lu bps",
                     (unsigned long)reserve, (unsigned long)required, (unsigned long)bps);
            return true;
        }
        if (esp_timer_get_time() >= deadline) {
            ESP_LOGW(kTag, "announcement postponed: radio reserve=%lu/%lu bytes bitrate=%lu bps",
                     (unsigned long)reserve, (unsigned long)required, (unsigned long)bps);
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return wifi_.connected();
}

bool ClockTtsService::announce(const ClockTtsSettings& settings,
                               const std::tm& local) {
    if (!net::validClockTtsSettings(settings) || !waitForNetworkReserve())
        return false;
    const char* language = settings_.languageCode();
    if (!validLanguageCode(language)) language = "en";
    char phrase_language[3] = {
        static_cast<char>(language[0] >= 'A' && language[0] <= 'Z'
                              ? language[0] - 'A' + 'a' : language[0]),
        static_cast<char>(language[1] >= 'A' && language[1] <= 'Z'
                              ? language[1] - 'A' + 'a' : language[1]),
        '\0'};
    char text[128]{};
    if (supportedPhraseLanguage(phrase_language)) {
        std::snprintf(text, sizeof(text), announcementFormat(phrase_language),
                      local.tm_hour, local.tm_min);
    } else {
        // A downloaded UI language may not have a built-in phrase template.
        // The locale-specific TTS voice still reads the unambiguous clock
        // value in that language instead of falling back to an English voice.
        std::snprintf(text, sizeof(text), "%02d:%02d", local.tm_hour,
                      local.tm_min);
    }
    uint8_t* mp3 = nullptr;
    size_t mp3_size = 0;
    const bool fetched = fetchSpeech(language, text, mp3, mp3_size);
    const bool queued = fetched && decodeAndQueue(mp3, mp3_size);
    heap_caps_free(mp3);
    ESP_LOGI(kTag, "announcement %s: language=%s text=\"%s\"",
             queued ? "queued" : "failed", language, text);
    return queued;
}

bool ClockTtsService::fetchSpeech(const char* language, const char* text,
                                  uint8_t*& data, size_t& size) const {
    data = static_cast<uint8_t*>(heap_caps_malloc(
        kMaximumMp3Bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    size = 0;
    if (!data) return false;

    const std::string encoded = urlEncode(text);
    char url[768]{};
    std::snprintf(url, sizeof(url),
                  "https://translate.google.com/translate_tts?ie=UTF-8&tl=%s&client=tw-ob&q=%s",
                  language, encoded.c_str());
    esp_http_client_config_t config{};
    config.url = url;
    config.timeout_ms = 3500;
    config.buffer_size = 2048;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.disable_auto_redirect = false;
    config.max_redirection_count = 3;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    bool okay = false;
    if (client) {
        esp_http_client_set_header(client, "Accept-Encoding", "identity");
        esp_http_client_set_header(client, "User-Agent", "FusionBeat/1.0");
        const esp_err_t opened = esp_http_client_open(client, 0);
        if (opened == ESP_OK) {
            const int64_t content_length = esp_http_client_fetch_headers(client);
            const int status = esp_http_client_get_status_code(client);
            // Google normally sends this endpoint with chunked transfer
            // encoding, for which ESP-IDF reports an unknown (-1) content
            // length. Keep the hard PSRAM limit, but accept that valid form
            // and read until the HTTP client reaches the end of the body.
            if (status == 200 &&
                (content_length < 0 || content_length == 0 ||
                 content_length <= static_cast<int64_t>(kMaximumMp3Bytes))) {
                const int64_t deadline = esp_timer_get_time() + kHttpDeadlineUs;
                while (size < kMaximumMp3Bytes &&
                       esp_timer_get_time() < deadline) {
                    const int received = esp_http_client_read(
                        client, reinterpret_cast<char*>(data + size),
                        static_cast<int>(std::min<size_t>(
                            2048, kMaximumMp3Bytes - size)));
                    if (received > 0) size += static_cast<size_t>(received);
                    else if (received == -ESP_ERR_HTTP_EAGAIN) {
                        vTaskDelay(pdMS_TO_TICKS(10));
                        continue;
                    } else break;
                    if (content_length > 0 &&
                        size >= static_cast<size_t>(content_length)) break;
                }
                okay = size > 0 && size < kMaximumMp3Bytes &&
                    (content_length <= 0 ||
                     size == static_cast<size_t>(content_length) ||
                     esp_http_client_is_complete_data_received(client));
            } else {
                ESP_LOGW(kTag, "TTS HTTP status=%d length=%lld", status,
                         static_cast<long long>(content_length));
            }
            esp_http_client_close(client);
        } else {
            ESP_LOGW(kTag, "TTS HTTPS open failed: %s",
                     esp_err_to_name(opened));
        }
        esp_http_client_cleanup(client);
    }
    if (!okay) {
        heap_caps_free(data);
        data = nullptr;
        size = 0;
    }
    return okay;
}

bool ClockTtsService::decodeAndQueue(const uint8_t* data, size_t size) const {
    if (!data || !size || !audio::ensureDecodersRegistered()) return false;
    esp_audio_simple_dec_cfg_t config{};
    config.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    config.use_frame_dec = false;
    esp_audio_simple_dec_handle_t decoder = nullptr;
    if (esp_audio_simple_dec_open(&config, &decoder) != ESP_AUDIO_ERR_OK)
        return false;

    uint8_t* decoded = static_cast<uint8_t*>(heap_caps_malloc(
        kInitialDecodedBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    size_t decoded_capacity = decoded ? kInitialDecodedBytes : 0;
    int16_t* native = nullptr;
    size_t native_bytes = 0;
    uint32_t sample_rate = 0;
    uint8_t channels = 0;
    bool okay = decoded != nullptr;

    esp_audio_simple_dec_raw_t raw{};
    raw.buffer = const_cast<uint8_t*>(data);
    raw.len = static_cast<uint32_t>(size);
    raw.eos = true;
    bool empty_eos_call = raw.len == 0;
    unsigned output_without_input = 0;
    while (okay && (raw.len || empty_eos_call)) {
        empty_eos_call = false;
        esp_audio_simple_dec_out_t out{};
        out.buffer = decoded;
        out.len = static_cast<uint32_t>(decoded_capacity);
        esp_audio_err_t result =
            esp_audio_simple_dec_process(decoder, &raw, &out);
        if (result == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
            if (out.needed_size <= decoded_capacity ||
                out.needed_size > kMaximumDecodedBlockBytes) {
                okay = false;
                break;
            }
            auto* resized = static_cast<uint8_t*>(heap_caps_realloc(
                decoded, out.needed_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (!resized) {
                okay = false;
                break;
            }
            decoded = resized;
            decoded_capacity = out.needed_size;
            out = {};
            out.buffer = decoded;
            out.len = static_cast<uint32_t>(decoded_capacity);
            result = esp_audio_simple_dec_process(decoder, &raw, &out);
        }
        if (result != ESP_AUDIO_ERR_OK) {
            const bool terminal = native_bytes > 0 &&
                (result == ESP_AUDIO_ERR_FAIL ||
                 result == ESP_AUDIO_ERR_DATA_LACK ||
                 result == ESP_AUDIO_ERR_HEADER_PARSE ||
                 result == ESP_AUDIO_ERR_NOT_FOUND);
            okay = terminal;
            break;
        }
        if (out.decoded_size) {
            esp_audio_simple_dec_info_t info{};
            if (esp_audio_simple_dec_get_info(decoder, &info) != ESP_AUDIO_ERR_OK ||
                info.bits_per_sample != 16 ||
                (info.channel != 1 && info.channel != 2) ||
                info.sample_rate < 8000 || info.sample_rate > 96000 ||
                (sample_rate && (sample_rate != info.sample_rate ||
                                 channels != info.channel)) ||
                native_bytes + out.decoded_size > kMaximumNativePcmBytes) {
                okay = false;
                break;
            }
            sample_rate = info.sample_rate;
            channels = info.channel;
            auto* resized = static_cast<int16_t*>(heap_caps_realloc(
                native, native_bytes + out.decoded_size,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (!resized) {
                okay = false;
                break;
            }
            native = resized;
            std::memcpy(reinterpret_cast<uint8_t*>(native) + native_bytes,
                        out.buffer, out.decoded_size);
            native_bytes += out.decoded_size;
        }
        if (raw.consumed > raw.len) {
            okay = false;
            break;
        }
        if (raw.consumed == 0) {
            if (!out.decoded_size) break;
            if (++output_without_input > 256) {
                okay = false;
                break;
            }
        } else {
            output_without_input = 0;
        }
        raw.buffer += raw.consumed;
        raw.len -= raw.consumed;
    }
    esp_audio_simple_dec_close(decoder);
    heap_caps_free(decoded);

    const size_t source_frame_bytes = channels * sizeof(int16_t);
    const size_t source_frames = source_frame_bytes
        ? native_bytes / source_frame_bytes : 0;
    const uint32_t target_rate = output_.currentSampleRate();
    if (!okay || !native || !source_frames || !target_rate) {
        heap_caps_free(native);
        return false;
    }
    const size_t target_frames = static_cast<size_t>(
        (static_cast<uint64_t>(source_frames) * target_rate +
         sample_rate - 1) / sample_rate);
    if (!target_frames || target_frames >
            (3U * 1024U * 1024U) / (2 * sizeof(int16_t))) {
        heap_caps_free(native);
        return false;
    }
    auto* stereo = static_cast<int16_t*>(heap_caps_malloc(
        target_frames * 2 * sizeof(int16_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!stereo) {
        heap_caps_free(native);
        return false;
    }
    const uint64_t position_step_q32 =
        (static_cast<uint64_t>(sample_rate) << 32) / target_rate;
    uint64_t position_q32 = 0;
    for (size_t frame = 0; frame < target_frames; ++frame,
                position_q32 += position_step_q32) {
        const size_t index = std::min<size_t>(position_q32 >> 32,
                                               source_frames - 1);
        const size_t next = std::min(index + 1, source_frames - 1);
        const uint32_t fraction = static_cast<uint32_t>(position_q32);
        for (size_t channel = 0; channel < 2; ++channel) {
            const size_t source_channel = channels == 1 ? 0 : channel;
            const int32_t first = native[index * channels + source_channel];
            const int32_t second = native[next * channels + source_channel];
            const int64_t interpolated =
                (static_cast<int64_t>(first) * (0x100000000ULL - fraction) +
                 static_cast<int64_t>(second) * fraction) >> 32;
            stereo[frame * 2 + channel] =
                static_cast<int16_t>(interpolated);
        }
    }
    heap_caps_free(native);
    const bool queued = output_.queueSpeech(stereo, target_frames, target_rate);
    heap_caps_free(stereo);
    if (queued) {
        ESP_LOGI(kTag, "decoded speech: %lu Hz/%u ch -> %lu Hz stereo, %u frames",
                 static_cast<unsigned long>(sample_rate), channels,
                 static_cast<unsigned long>(target_rate),
                 static_cast<unsigned>(target_frames));
    }
    return queued;
}

} // namespace app

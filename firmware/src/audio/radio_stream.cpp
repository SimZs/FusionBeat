#include "audio/radio_stream.h"
#include "media/stream_text.h"
#include "audio/local_metadata.h"
#include "audio/decoder_registry.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <new>
#include <ctime>
#include <cctype>
#include <cstdlib>
#include <cmath>

#include "app/event_bus.h"
#include "app/playback_state.h"
#include "esp_aac_dec.h"
#include "esp_heap_caps.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "net/station_metadata.h"
#include "net/radio_server_addresses.h"

namespace {
constexpr char kTag[] = "fusionbeat_radio";
constexpr char kMetadataTag[] = "fusionbeat_meta";
constexpr char kLoudnessTag[] = "fusionbeat_loudness";
constexpr float kLoudnessProbeTargetLufs = -18.0f;
constexpr float kLoudnessMinimumGainDb = -15.0f;
constexpr float kLoudnessMaximumGainDb = 6.0f;
constexpr float kLimiterCeilingDbfs = -1.0f;
constexpr uint32_t kMinimumProfileGatedBlocks = 50;
constexpr int64_t kProfileSaveIntervalUs = 30 * 1000000LL;
constexpr int16_t kProfileSaveDifferenceTenthsDb = 5;
constexpr size_t kDecodedBufferBytes = 16 * 1024;
constexpr size_t kStereoBufferBytes = 32 * 1024;
constexpr size_t kMaxDecodedBufferBytes = 128 * 1024;
constexpr size_t kMaxStereoBufferBytes = 256 * 1024;
// Keep incomplete Ogg pages until the next HTTP read. A page can exceed 64 KiB.
constexpr size_t kMaxCompressedBufferBytes = 128 * 1024;
// The network producer and decoder intentionally use separate PSRAM buffers.
// This lets socket/TLS waits overlap decoding and loudness processing instead
// of serialising every stage in one task.
constexpr size_t kNetworkStreamBytes = 256 * 1024;
constexpr size_t kMaxNetworkStreamBytes = 2 * 1024 * 1024;
// High-rate (typically lossless) live streams arrive only slightly faster than
// real time: a 2 Mbit/s FLAC station measured about 2.4 Mbit/s of headroom.
// Their compressed reserve can therefore only grow while decoding waits, so it
// is sized and refilled in seconds instead of fixed byte counts. A 64 KiB
// refill was only 0.26 s at 2 Mbit/s and caused back-to-back underruns.
constexpr uint32_t kHighRateStreamKbps = 512;
constexpr uint32_t kUnratedLosslessKbps = 1500;
constexpr uint32_t kHighRateStartupMs = 3000;
constexpr uint32_t kHighRateRefillMs = 5000;
constexpr uint32_t kHighRateRepeatRefillMs = 8000;
constexpr uint32_t kHighRateBufferMs = 8000;
constexpr int64_t kRepeatUnderrunWindowUs = 60 * 1000000LL;
// Fallback allocation when the time-based reserve does not fit in PSRAM.
constexpr size_t kUnknownFlacReserveBytes = 750000;
constexpr size_t kUnknownFlacStartupBytes = 375000;
// A live server only sends at playback speed.  Decode must therefore wait for
// a real compressed-data reserve instead of immediately consuming the first
// packet.  The bounded fallback keeps very low-bitrate stations responsive.
constexpr size_t kNetworkPrefillTargetBytes = 96 * 1024;
constexpr size_t kNetworkPrefillMinimumBytes = 32 * 1024;
constexpr int64_t kNetworkPrefillMaximumWaitUs = 15 * 1000000LL;
// A paced 128-kbit/s station commonly settles below the startup target once
// decoding begins.  Keep enough compressed audio for roughly 4.5 seconds,
// but do not permanently suppress external metadata on those stations.
constexpr size_t kExternalMetadataReserveBytes = 72 * 1024;
// esp_http_client_read() tries to fill the requested length before returning.
// Keep the proven 2 KiB read quantum so a paced live stream is handed to the
// decoder promptly instead of waiting for a large application read to fill.
constexpr size_t kHttpReadBytes = 2 * 1024;
constexpr size_t kHttpClientBufferBytes = 4 * 1024;
constexpr size_t kDecoderProbeBytes = 96 * 1024;
// The reader may reopen an HTTPS connection itself, so it needs room for a
// TLS handshake. The stack lives in PSRAM.
constexpr size_t kNetworkTaskStackBytes = 12 * 1024;
constexpr int64_t kDecoderYieldIntervalUs = 200000;
constexpr int64_t kStreamIdleTimeoutUs = 10 * 1000000LL;
// Web radio: a lost or stalled connection is reopened in the background while
// buffered audio keeps playing. The decoder restarts at the exact byte where
// the new connection begins, so the PCM output never stops for it.
constexpr int64_t kStreamStallReconnectUs = 5 * 1000000LL;
constexpr uint32_t kMaxReconnectAttempts = 5;
constexpr uint32_t kReconnectBackoffMs[kMaxReconnectAttempts] = {0, 1000, 2000, 4000, 4000};
// A reconnect that delivers less than this before failing again counts as a
// failed attempt, so a server that accepts and drops at once cannot loop.
constexpr uint64_t kReconnectHealthyBytes = 64 * 1024;
constexpr UBaseType_t kMaxPendingSplices = 4;
constexpr uint32_t kReaderStopTimeoutMs = 3500;
constexpr uint32_t kReaderReconnectStopTimeoutMs = 15000;
constexpr int kMaxRedirects = 5;
// MP3 and raw ADTS AAC can safely resynchronise after a byte-range jump.  A
// short compressed-audio pre-roll keeps decoder delay out of the audible
// result and lets the existing PCM discard path land on the requested time.
constexpr uint32_t kDlnaRangeSeekMinimumMs = 5000;
constexpr uint32_t kDlnaRangeSeekPrerollMs = 4000;

bool containsIgnoreCase(const char* text, const char* needle) {
    if (!text || !needle || !*needle) return false;
    for (const char* candidate = text; *candidate; ++candidate) {
        const char* a = candidate;
        const char* b = needle;
        while (*a && *b && std::tolower(static_cast<unsigned char>(*a)) ==
                            std::tolower(static_cast<unsigned char>(*b))) {
            ++a;
            ++b;
        }
        if (!*b) return true;
    }
    return false;
}

bool equalsIgnoreCase(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b && std::tolower(static_cast<unsigned char>(*a)) ==
                        std::tolower(static_cast<unsigned char>(*b))) {
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

bool parseContentRange(const char* value, uint64_t& start, uint64_t& total) {
    if (!value) return false;
    while (std::isspace(static_cast<unsigned char>(*value))) ++value;
    if (!containsIgnoreCase(value, "bytes")) return false;
    const char* cursor = value;
    while (*cursor && !std::isdigit(static_cast<unsigned char>(*cursor))) ++cursor;
    if (!*cursor) return false;
    char* end = nullptr;
    const unsigned long long parsed_start = std::strtoull(cursor, &end, 10);
    if (!end || end == cursor || *end != '-') return false;
    cursor = end + 1;
    (void)std::strtoull(cursor, &end, 10);
    if (!end || *end != '/') return false;
    cursor = end + 1;
    if (*cursor == '*') return false;
    const unsigned long long parsed_total = std::strtoull(cursor, &end, 10);
    while (end && std::isspace(static_cast<unsigned char>(*end))) ++end;
    if (!end || end == cursor || *end || !parsed_total) return false;
    start = parsed_start;
    total = parsed_total;
    return parsed_start < parsed_total;
}

bool supportsApproximateDlnaRangeSeek(const char* url, const char* content_type) {
    return containsIgnoreCase(content_type, "audio/mpeg") ||
           containsIgnoreCase(content_type, "audio/mp3") ||
           containsIgnoreCase(content_type, "audio/aac") ||
           containsIgnoreCase(content_type, "audio/aacp") ||
           containsIgnoreCase(url, ".mp3") ||
           containsIgnoreCase(url, ".aac");
}

uint16_t readLe16(const uint8_t* value) {
    return static_cast<uint16_t>(value[0]) |
           (static_cast<uint16_t>(value[1]) << 8);
}

uint32_t readLe32(const uint8_t* value) {
    return static_cast<uint32_t>(value[0]) |
           (static_cast<uint32_t>(value[1]) << 8) |
           (static_cast<uint32_t>(value[2]) << 16) |
           (static_cast<uint32_t>(value[3]) << 24);
}

struct WavRangeInfo {
    uint32_t sample_rate = 0;
    uint32_t byte_rate = 0;
    uint16_t block_align = 0;
    uint64_t data_offset = 0;
    uint64_t data_size = 0;
};

bool parseWavRangeInfo(const uint8_t* data, size_t length,
                       WavRangeInfo& info) {
    if (!data || length < 12 || std::memcmp(data, "RIFF", 4) != 0 ||
        std::memcmp(data + 8, "WAVE", 4) != 0) return false;
    for (size_t position = 12; position + 8 <= length;) {
        const uint8_t* chunk = data + position;
        const uint32_t chunk_size = readLe32(chunk + 4);
        const size_t payload = position + 8;
        if (std::memcmp(chunk, "fmt ", 4) == 0 && chunk_size >= 14 &&
            payload + 14 <= length) {
            info.sample_rate = readLe32(data + payload + 4);
            info.byte_rate = readLe32(data + payload + 8);
            info.block_align = readLe16(data + payload + 12);
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            info.data_offset = payload;
            info.data_size = chunk_size;
            break;
        }
        const uint64_t next = static_cast<uint64_t>(payload) + chunk_size +
                              (chunk_size & 1U);
        if (next > length || next <= position) break;
        position = static_cast<size_t>(next);
    }
    return info.sample_rate && info.byte_rate && info.block_align &&
           info.data_offset && info.data_offset <= length;
}

bool isWavResource(const char* url, const char* content_type) {
    return containsIgnoreCase(content_type, "wav") ||
           containsIgnoreCase(url, ".wav") ||
           containsIgnoreCase(url, "format=WAV");
}

uint32_t icyNumber(const char* value, uint32_t maximum) {
    if (!value) return 0;
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(value, &end, 10);
    while (end && std::isspace(static_cast<unsigned char>(*end))) ++end;
    return end != value && end && *end == '\0' && parsed > 0 && parsed <= maximum
        ? static_cast<uint32_t>(parsed) : 0;
}

constexpr size_t bytesForMs(uint32_t kbps, uint32_t ms) {
    return static_cast<size_t>(static_cast<uint64_t>(kbps) * ms / 8U);
}

constexpr size_t metadataPrefillBytes(uint32_t kbps) {
    // Filling the PCM queue consumes about 1.5 s at 44.1 kHz. Budget two
    // seconds of encoded audio so the first metadata lookup still has its reserve.
    const size_t pcm_fill_budget = kbps * 1000U / 8U * 2U;
    return std::clamp(kExternalMetadataReserveBytes + pcm_fill_budget,
                      kNetworkPrefillTargetBytes, kNetworkStreamBytes - kHttpReadBytes);
}

// ICY does not define one mandatory metadata charset. Modern stations usually
// send UTF-8, while many Central-European Icecast/Shoutcast servers still send
// Windows-1250. LVGL and the WebUI both require valid UTF-8, so preserve a
// valid UTF-8 field and transcode only an invalid one.
constexpr uint16_t kWindows1250Codepoints[128] = {
    0x20ac, 0xfffd, 0x201a, 0xfffd, 0x201e, 0x2026, 0x2020, 0x2021,
    0xfffd, 0x2030, 0x0160, 0x2039, 0x015a, 0x0164, 0x017d, 0x0179,
    0xfffd, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
    0xfffd, 0x2122, 0x0161, 0x203a, 0x015b, 0x0165, 0x017e, 0x017a,
    0x00a0, 0x02c7, 0x02d8, 0x0141, 0x00a4, 0x0104, 0x00a6, 0x00a7,
    0x00a8, 0x00a9, 0x015e, 0x00ab, 0x00ac, 0x00ad, 0x00ae, 0x017b,
    0x00b0, 0x00b1, 0x02db, 0x0142, 0x00b4, 0x00b5, 0x00b6, 0x00b7,
    0x00b8, 0x0105, 0x015f, 0x00bb, 0x013d, 0x02dd, 0x013e, 0x017c,
    0x0154, 0x00c1, 0x00c2, 0x0102, 0x00c4, 0x0139, 0x0106, 0x00c7,
    0x010c, 0x00c9, 0x0118, 0x00cb, 0x011a, 0x00cd, 0x00ce, 0x010e,
    0x0110, 0x0143, 0x0147, 0x00d3, 0x00d4, 0x0150, 0x00d6, 0x00d7,
    0x0158, 0x016e, 0x00da, 0x0170, 0x00dc, 0x00dd, 0x0162, 0x00df,
    0x0155, 0x00e1, 0x00e2, 0x0103, 0x00e4, 0x013a, 0x0107, 0x00e7,
    0x010d, 0x00e9, 0x0119, 0x00eb, 0x011b, 0x00ed, 0x00ee, 0x010f,
    0x0111, 0x0144, 0x0148, 0x00f3, 0x00f4, 0x0151, 0x00f6, 0x00f7,
    0x0159, 0x016f, 0x00fa, 0x0171, 0x00fc, 0x00fd, 0x0163, 0x02d9,
};

bool validUtf8(const char* text, size_t length) {
    size_t offset = 0;
    while (offset < length) {
        const auto lead = static_cast<uint8_t>(text[offset]);
        if (lead <= 0x7f) {
            ++offset;
            continue;
        }
        size_t count = 0;
        if (lead >= 0xc2 && lead <= 0xdf) count = 2;
        else if (lead >= 0xe0 && lead <= 0xef) count = 3;
        else if (lead >= 0xf0 && lead <= 0xf4) count = 4;
        else return false;
        if (offset + count > length) return false;
        for (size_t tail = 1; tail < count; ++tail) {
            const auto byte = static_cast<uint8_t>(text[offset + tail]);
            if ((byte & 0xc0) != 0x80) return false;
        }
        const auto second = static_cast<uint8_t>(text[offset + 1]);
        if ((lead == 0xe0 && second < 0xa0) ||
            (lead == 0xed && second >= 0xa0) ||
            (lead == 0xf0 && second < 0x90) ||
            (lead == 0xf4 && second >= 0x90)) return false;
        offset += count;
    }
    return true;
}

size_t appendUtf8(char* output, size_t capacity, size_t used, uint32_t codepoint) {
    uint8_t bytes[3]{};
    size_t count = 0;
    if (codepoint <= 0x7f) {
        bytes[0] = static_cast<uint8_t>(codepoint);
        count = 1;
    } else if (codepoint <= 0x7ff) {
        bytes[0] = static_cast<uint8_t>(0xc0 | (codepoint >> 6));
        bytes[1] = static_cast<uint8_t>(0x80 | (codepoint & 0x3f));
        count = 2;
    } else {
        bytes[0] = static_cast<uint8_t>(0xe0 | (codepoint >> 12));
        bytes[1] = static_cast<uint8_t>(0x80 | ((codepoint >> 6) & 0x3f));
        bytes[2] = static_cast<uint8_t>(0x80 | (codepoint & 0x3f));
        count = 3;
    }
    if (used + count >= capacity) return used;
    std::memcpy(output + used, bytes, count);
    output[used + count] = '\0';
    return used + count;
}

void copyTitle(char* destination, size_t capacity, const char* source, size_t length) {
    if (!destination || !capacity) return;
    destination[0] = '\0';
    if (!source || !length) return;
    if (validUtf8(source, length)) {
        size_t count = std::min(length, capacity - 1);
        if (count < length) {
            while (count && (static_cast<uint8_t>(source[count]) & 0xc0) == 0x80) --count;
        }
        for (size_t i = 0; i < count; ++i) {
            const auto byte = static_cast<uint8_t>(source[i]);
            destination[i] = byte < 0x20 || byte == 0x7f ? ' ' : source[i];
        }
        destination[count] = '\0';
        return;
    }

    size_t used = 0;
    for (size_t i = 0; i < length; ++i) {
        const auto byte = static_cast<uint8_t>(source[i]);
        const uint32_t codepoint = byte < 0x80
            ? (byte < 0x20 || byte == 0x7f ? static_cast<uint32_t>(' ') : byte)
            : kWindows1250Codepoints[byte - 0x80];
        const size_t next = appendUtf8(destination, capacity, used, codepoint);
        if (next == used && codepoint != 0) break;
        used = next;
    }
}

bool extractStreamTitle(const char* metadata, char* title, size_t capacity) {
    constexpr char kKey[] = "StreamTitle";
    const char* cursor = metadata;
    while (cursor && *cursor) {
        while (*cursor == ';' || std::isspace(static_cast<unsigned char>(*cursor))) ++cursor;
        if (!*cursor) break;
        const char* key = cursor;
        size_t i = 0;
        while (kKey[i] && key[i] &&
               std::tolower(static_cast<unsigned char>(key[i])) ==
                   std::tolower(static_cast<unsigned char>(kKey[i]))) ++i;
        if (kKey[i]) {
            while (*cursor && *cursor != ';') ++cursor;
            continue;
        }
        cursor = key + i;
        while (*cursor == ' ') ++cursor;
        if (*cursor != '=') {
            while (*cursor && *cursor != ';') ++cursor;
            continue;
        }
        ++cursor;
        while (*cursor == ' ') ++cursor;
        const char quote = *cursor == '\'' || *cursor == '"' ? *cursor++ : '\0';
        const char* start = cursor;
        const char* end = cursor;
        if (quote) {
            // Apostrophes within a title are not delimiters unless followed
            // by the end of this metadata field.
            while (*end && !(*end == quote && (end[1] == ';' || end[1] == '\0'))) ++end;
        } else {
            while (*end && *end != ';') ++end;
        }
        while (start < end && std::isspace(static_cast<unsigned char>(*start))) ++start;
        while (end > start && std::isspace(static_cast<unsigned char>(end[-1]))) --end;
        copyTitle(title, capacity, start, static_cast<size_t>(end - start));
        return true;
    }
    return false;
}

const char* codecName(esp_audio_simple_dec_type_t type) {
    switch (type) {
        case ESP_AUDIO_SIMPLE_DEC_TYPE_AAC: return "AAC";
        case ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC: return "FLAC";
        case ESP_AUDIO_SIMPLE_DEC_TYPE_OGG: return "Ogg";
        case ESP_AUDIO_SIMPLE_DEC_TYPE_WAV: return "WAV";
        default: return "MP3";
    }
}

bool containsBytes(const uint8_t* data, size_t length, const char* needle,
                   size_t needle_length) {
    if (!data || !needle || !needle_length || length < needle_length) return false;
    for (size_t offset = 0; offset + needle_length <= length; ++offset) {
        if (std::memcmp(data + offset, needle, needle_length) == 0) return true;
    }
    return false;
}

const char* containedCodecName(esp_audio_simple_dec_type_t type,
                               const uint8_t* data, size_t length) {
    if (type != ESP_AUDIO_SIMPLE_DEC_TYPE_OGG) return codecName(type);
    // Ogg is a container. Its first identification packet names the actual
    // codec, which is what users expect on the player screen.
    if (containsBytes(data, length, "\x7f" "FLAC", 5) ||
        containsBytes(data, length, "fLaC", 4)) return "FLAC";
    if (containsBytes(data, length, "OpusHead", 8)) return "Opus";
    if (containsBytes(data, length, "\x01" "vorbis", 7)) return "Vorbis";
    return "Ogg";
}

esp_audio_simple_dec_type_t chooseCodec(const char* url, const char* content_type,
                                         const uint8_t* data, size_t length) {
    // Native FLAC and Ogg-wrapped FLAC need different parser paths.
    if (length >= 4 && std::memcmp(data, "fLaC", 4) == 0) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC;
    }
    if (length >= 4 && std::memcmp(data, "OggS", 4) == 0) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_OGG;
    }
    // Synology Media Server can expose large/hi-res FLAC items through its
    // genericoder endpoint as a streaming PCM WAV resource. Prefer the actual
    // container signature; Content-Type and the URL remain safe fallbacks.
    if (length >= 12 && std::memcmp(data, "RIFF", 4) == 0 &&
        std::memcmp(data + 8, "WAVE", 4) == 0) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_WAV;
    }
    if (containsIgnoreCase(content_type, "mpegurl") ||
        containsIgnoreCase(content_type, "scpls") ||
        containsIgnoreCase(content_type, "text/") ||
        containsIgnoreCase(url, ".m3u8") || containsIgnoreCase(url, ".pls")) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
    }
    if (containsIgnoreCase(content_type, "flac") || containsIgnoreCase(url, "flac")) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
    }
    if (containsIgnoreCase(content_type, "wav") ||
        containsIgnoreCase(url, ".wav") ||
        containsIgnoreCase(url, "format=WAV")) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_WAV;
    }
    if (containsIgnoreCase(content_type, "aac") ||
        containsIgnoreCase(url, ".aac") || containsIgnoreCase(url, "/aac-")) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
    }
    // ADTS begins with a 12-bit sync word; the MPEG-2/4 ID bit may vary.
    if (length >= 2 && data[0] == 0xff && (data[1] & 0xf6) == 0xf0) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
    }
    return ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
}

template<typename T>
void updateAtomicMaximum(std::atomic<T>& value, T candidate) {
    T current = value.load(std::memory_order_relaxed);
    while (candidate > current &&
           !value.compare_exchange_weak(current, candidate,
                                        std::memory_order_relaxed,
                                        std::memory_order_relaxed)) {}
}
}

namespace audio {

void RadioStream::status(app::TextId message) {
    if (!enabled_.load(std::memory_order_acquire)) return;
    app::UiEvent event{};
    event.kind = app::UiEventKind::StatusChanged;
    event.generation = 1;
    event.text_id = message;
    app::post_ui(event);
    ESP_LOGI(kTag, "%s", app::builtinText(app::BuiltinLanguage::English, message));
}

bool RadioStream::begin() {
    if (!selection_mutex_) selection_mutex_ = xSemaphoreCreateMutex();
    if (!dlna_track_) {
        dlna_track_ = static_cast<net::dlna::PlaybackTrack*>(heap_caps_calloc(
            1, sizeof(net::dlna::PlaybackTrack),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!selection_mutex_ || !dlna_track_) return false;
    // ESP Audio Codec recommends about 20 KiB of decoder task stack. Ogg/Opus
    // can exceed the old 12 KiB budget and corrupt FreeRTOS task lists.
    // Decode/DSP shares core 1 with the higher-priority blocking I2S writer.
    // This leaves core 0 for Wi-Fi ingest and LVGL while I2S can always preempt.
    if (xTaskCreatePinnedToCore(taskEntry, "radio_stream", 24 * 1024, this, 4, nullptr, 1) != pdPASS) {
        return false;
    }
    if (xTaskCreatePinnedToCoreWithCaps(
            metadataTaskEntry, "station_meta", 12288, this, 1, nullptr, 0,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGW(kMetadataTag, "external metadata task unavailable; audio will continue");
    }
    return true;
}

bool RadioStream::selectDlnaTrack(const net::dlna::PlaybackTrack& track,
                                  size_t index, uint32_t ui_generation,
                                  uint32_t start_position_ms) {
    if (!selection_mutex_ || !dlna_track_ || !track.resource_url[0] ||
        xSemaphoreTake(selection_mutex_, pdMS_TO_TICKS(100)) != pdTRUE) {
        return false;
    }
    *dlna_track_ = track;
    xSemaphoreGive(selection_mutex_);
    stream_mode_.store(StreamMode::DlnaTrack, std::memory_order_release);
    selected_.store(index, std::memory_order_release);
    ui_generation_.store(ui_generation, std::memory_order_release);
    dlna_position_ms_.store(start_position_ms, std::memory_order_release);
    revision_.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

bool RadioStream::waitIdle(TickType_t timeout) const {
    const TickType_t started = xTaskGetTickCount();
    while (active_.load(std::memory_order_acquire)) {
        if (xTaskGetTickCount() - started >= timeout) return false;
        vTaskDelay(1);
    }
    return true;
}

void RadioStream::taskEntry(void* context) {
    static_cast<RadioStream*>(context)->run();
}

void RadioStream::metadataTaskEntry(void* context) {
    static_cast<RadioStream*>(context)->runMetadata();
}

void RadioStream::networkTaskEntry(void* context) {
    auto& reader = *static_cast<NetworkReaderContext*>(context);
    reader.owner->readNetwork(reader);
    reader.stack_high_water = uxTaskGetStackHighWaterMark(nullptr);
    reader.done.store(true, std::memory_order_release);
    xSemaphoreGive(reader.stopped);
    // The owner deletes this task after observing `stopped`.
    // Suspending here guarantees the stack/context are no longer touched.
    vTaskSuspend(nullptr);
}

void RadioStream::readNetwork(NetworkReaderContext& reader) {
    DownloadContext& context = *reader.download;
    int64_t last_payload_us = esp_timer_get_time();
    // Time since the reader was last ready for more data. Unlike
    // last_payload_us it excludes waits for space in a full buffer.
    int64_t ready_since_us = last_payload_us;
    while (!reader.cancel.load(std::memory_order_acquire) &&
           enabled_.load(std::memory_order_acquire) && reader.revision == revision()) {
        const int64_t read_started = esp_timer_get_time();
        const int bytes = esp_http_client_read(
            reader.client, reinterpret_cast<char*>(reader.read_buffer),
            static_cast<int>(reader.read_capacity));
        context.http_read_us.fetch_add(esp_timer_get_time() - read_started,
                                       std::memory_order_relaxed);
        if (bytes > 0) {
            context.http_reads.fetch_add(1, std::memory_order_relaxed);
            const int64_t now = esp_timer_get_time();
            const uint32_t gap_ms = static_cast<uint32_t>((now - last_payload_us) / 1000);
            updateAtomicMaximum(context.worst_read_gap_ms, gap_ms);
            last_payload_us = now;
            context.input_bytes.fetch_add(static_cast<uint32_t>(bytes),
                                          std::memory_order_relaxed);

            size_t offset = 0;
            while (offset < static_cast<size_t>(bytes) &&
                   !reader.cancel.load(std::memory_order_acquire) &&
                   enabled_.load(std::memory_order_acquire) && reader.revision == revision()) {
                const int64_t wait_started = esp_timer_get_time();
                const size_t sent = xStreamBufferSend(
                    reader.stream, reader.read_buffer + offset,
                    static_cast<size_t>(bytes) - offset, pdMS_TO_TICKS(50));
                context.network_wait_us.fetch_add(esp_timer_get_time() - wait_started,
                                                   std::memory_order_relaxed);
                if (!sent) continue;
                offset += sent;
                const uint32_t buffered = static_cast<uint32_t>(
                    xStreamBufferBytesAvailable(reader.stream));
                network_buffered_bytes_.store(buffered,
                                              std::memory_order_release);
                updateAtomicMaximum(
                    context.network_high_water_bytes,
                    buffered);
            }
            reader.written_bytes += offset;
            reader.bytes_since_reconnect += offset;
            if (reader.bytes_since_reconnect >= kReconnectHealthyBytes) reader.failed_reconnects = 0;
            if (offset != static_cast<size_t>(bytes)) {
                reader.end_reason = "station changed or decoder stopped";
                break;
            }
            ready_since_us = esp_timer_get_time();
            continue;
        }
        const char* lost_reason = nullptr;
        app::TextId lost_failure = app::TextId::RadioReadFailed;
        if (bytes == -ESP_ERR_HTTP_EAGAIN) {
            context.http_eagain.fetch_add(1, std::memory_order_relaxed);
            const int64_t now = esp_timer_get_time();
            const bool stalled = reader.allow_reconnect
                ? now - ready_since_us >= kStreamStallReconnectUs
                : now - last_payload_us >= kStreamIdleTimeoutUs;
            if (!stalled) continue;
            lost_reason = "stream idle timeout";
            lost_failure = app::TextId::RadioDataTimeout;
        } else {
            lost_reason = bytes == 0 ? "stream closed" : "HTTP read failed";
            if (bytes == 0) lost_failure = app::TextId::RadioStreamClosed;
        }
        if (!reader.allow_reconnect || !reconnectStream(reader, lost_reason)) {
            reader.end_reason = lost_reason;
            reader.failure_reason = lost_failure;
            break;
        }
        ready_since_us = esp_timer_get_time();
    }
    if (!enabled_.load(std::memory_order_acquire) || reader.revision != revision()) {
        reader.end_reason = "station changed or stopped";
    } else if (reader.cancel.load(std::memory_order_acquire) &&
               std::strcmp(reader.end_reason, "connection ended") == 0) {
        reader.end_reason = "decoder stopped";
    }
}

bool RadioStream::reconnectStream(NetworkReaderContext& reader, const char* reason) {
    DownloadContext& context = *reader.download;
    const auto keep_running = [&]() {
        return !reader.cancel.load(std::memory_order_acquire) &&
               enabled_.load(std::memory_order_acquire) && reader.revision == revision();
    };
    // A connection that died before delivering a healthy amount of audio is
    // itself a failed attempt.
    if (reader.bytes_since_reconnect < kReconnectHealthyBytes && context.reconnects.load(
            std::memory_order_relaxed)) {
        ++reader.failed_reconnects;
    }
    reader.reconnecting.store(true, std::memory_order_release);
    bool reconnected = false;
    while (!reconnected && reader.failed_reconnects < kMaxReconnectAttempts && keep_running()) {
        const uint32_t delay_ms = kReconnectBackoffMs[reader.failed_reconnects];
        for (uint32_t waited = 0; waited < delay_ms && keep_running(); waited += 50) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (!keep_running()) break;
        ESP_LOGW(kTag, "connection lost (%s), %u bytes buffered; background reconnect %lu/%lu",
                 reason, static_cast<unsigned>(xStreamBufferBytesAvailable(reader.stream)),
                 static_cast<unsigned long>(reader.failed_reconnects + 1),
                 static_cast<unsigned long>(kMaxReconnectAttempts));
        esp_http_client_close(reader.client);
        StreamSplice splice{};
        context.reconnect_headers = &splice;
        esp_err_t result = ESP_FAIL;
        int64_t content_length = -1;
        int code = 0;
        {
            net::RadioServerAddresses addresses;
            result = addresses.open(reader.client);
            while (result == ESP_ERR_HTTP_CONNECT && addresses.hasAlternative() && keep_running()) {
                esp_http_client_close(reader.client);
                result = addresses.open(reader.client);
            }
        }
        if (result == ESP_OK) {
            content_length = esp_http_client_fetch_headers(reader.client);
            code = esp_http_client_get_status_code(reader.client);
        }
        context.reconnect_headers = nullptr;
        if (result == ESP_OK && content_length >= 0 && code == 200) {
            splice.offset = reader.written_bytes;
            if (xQueueSend(reader.splices, &splice, 0) != pdTRUE) {
                ESP_LOGE(kTag, "too many pending stream splices; giving up");
                break;
            }
            reader.bytes_since_reconnect = 0;
            const uint32_t total = context.reconnects.fetch_add(1, std::memory_order_relaxed) + 1;
            ESP_LOGI(kTag, "stream reconnected in background: splice=%llu metaint=%lu "
                     "content-type=%s buffered=%u total=%lu",
                     static_cast<unsigned long long>(splice.offset),
                     static_cast<unsigned long>(splice.metadata_interval),
                     splice.content_type[0] ? splice.content_type : "unspecified",
                     static_cast<unsigned>(xStreamBufferBytesAvailable(reader.stream)),
                     static_cast<unsigned long>(total));
            reconnected = true;
            break;
        }
        ESP_LOGW(kTag, "background reconnect failed: %s status=%d",
                 esp_err_to_name(result), code);
        ++reader.failed_reconnects;
    }
    ESP_LOGI(kTag, "HTTP reader after reconnect: stack_hwm=%u", 
             static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    reader.reconnecting.store(false, std::memory_order_release);
    return reconnected;
}

void RadioStream::restartStreamParsing(DownloadContext& context, const StreamSplice& splice) {
    // The new connection starts a fresh byte stream (container headers, ICY
    // counter, optional ID3). Reset every parser, but leave the PCM output,
    // gain and loudness state alone so queued audio keeps playing.
    if (context.decoder) {
        esp_audio_simple_dec_close(context.decoder);
        context.decoder = nullptr;
    }
    context.decoder_type = ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
    context.format_ready = false;
    context.compressed_used = 0;
    context.audio_bytes_without_pcm = 0;
    context.ogg_header_used = 0;
    context.ogg_payload_left = 0;
    context.vorbis_serial = 0;
    context.vorbis_serial_known = false;
    context.track_vorbis_pages = false;
    context.track_flac_pages = false;
    context.flac_headers = false;
    context.flac_tag_page = false;
    context.flac_serial = 0;
    context.lace_index = 0;
    context.lace_offset = 0;
    context.packet_bytes = 0;
    context.packet_type = 0;
    context.leading_id3_checked = false;
    context.leading_id3_remaining = 0;
    context.estimate_flac_bitrate = false;
    context.bitrate_window_bytes = 0;
    context.bitrate_window_frames = 0;
    context.metadata_interval = splice.metadata_interval;
    context.audio_until_metadata = splice.metadata_interval;
    context.metadata_remaining = 0;
    context.metadata_used = 0;
    if (splice.content_type[0]) {
        std::snprintf(context.content_type, sizeof(context.content_type), "%s",
                      splice.content_type);
    }
    if (splice.icy_bitrate_kbps) context.icy_bitrate_kbps = splice.icy_bitrate_kbps;
    ESP_LOGI(kTag, "stream splice reached at %llu bytes; decoder restarted, PCM kept",
             static_cast<unsigned long long>(splice.offset));
}

esp_err_t RadioStream::httpEvent(esp_http_client_event_t* event) {
    auto* context = static_cast<DownloadContext*>(event->user_data);
    if (context && context->reconnect_headers && event->event_id == HTTP_EVENT_ON_HEADER &&
        event->header_key && event->header_value) {
        StreamSplice& splice = *context->reconnect_headers;
        if (equalsIgnoreCase(event->header_key, "content-type")) {
            std::snprintf(splice.content_type, sizeof(splice.content_type), "%s",
                          event->header_value);
        } else if (context->allow_icy_metadata &&
                   equalsIgnoreCase(event->header_key, "icy-metaint")) {
            splice.metadata_interval = icyNumber(event->header_value, 4 * 1024 * 1024);
        } else if (context->allow_icy_metadata &&
                   equalsIgnoreCase(event->header_key, "icy-br")) {
            splice.icy_bitrate_kbps = icyNumber(event->header_value, 10000);
        }
        return ESP_OK;
    }
    if (context && event->event_id == HTTP_EVENT_ON_HEADER &&
        event->header_key && event->header_value) {
        if (equalsIgnoreCase(event->header_key, "content-type")) {
            std::snprintf(context->content_type, sizeof(context->content_type), "%s",
                          event->header_value);
        } else if (context->allow_icy_metadata &&
                   equalsIgnoreCase(event->header_key, "icy-metaint")) {
            context->metadata_interval = icyNumber(event->header_value, 4 * 1024 * 1024);
        } else if (context->allow_icy_metadata &&
                   equalsIgnoreCase(event->header_key, "icy-br")) {
            context->icy_bitrate_kbps = icyNumber(event->header_value, 10000);
        } else if (context->allow_icy_metadata &&
                   equalsIgnoreCase(event->header_key, "icy-name") &&
                   !context->force_playlist_station_name) {
            copyTitle(context->station_name, sizeof(context->station_name),
                      event->header_value, std::strlen(event->header_value));
        } else if (equalsIgnoreCase(event->header_key, "accept-ranges") &&
                   containsIgnoreCase(event->header_value, "bytes")) {
            context->response_accepts_ranges = true;
        } else if (equalsIgnoreCase(event->header_key, "content-range")) {
            parseContentRange(event->header_value,
                              context->response_range_start,
                              context->response_range_total);
        }
    }
    return ESP_OK; // Cancellation is handled by the bounded read loop, not this callback.
}

void RadioStream::publishMetadata(DownloadContext& context) {
    // These stations publish slogans or empty ICY titles; the separate
    // metadata lookup owns their title line to avoid flicker and stale text.
    if (context.external_metadata) return;
    context.metadata[context.metadata_used] = '\0';
    char title[sizeof(context.last_title)] = {};
    if (!extractStreamTitle(context.metadata, title, sizeof(title))) {
        if (context.metadata_nonempty <= 2) {
            char prefix[65] = {};
            char hex[3 * 16 + 1] = {};
            const size_t count = std::min<size_t>(context.metadata_used, 64);
            for (size_t i = 0; i < count; ++i) {
                const unsigned char byte = static_cast<unsigned char>(context.metadata[i]);
                prefix[i] = byte >= 0x20 && byte <= 0x7e ? byte : '.';
                if (i < 16) std::snprintf(hex + 3 * i, sizeof(hex) - 3 * i, "%02X ", byte);
            }
            ESP_LOGW(kTag, "ICY unparsed: length=%u prefix='%s' first16=%s",
                     static_cast<unsigned>(context.metadata_used), prefix, hex);
        }
        return;
    }
    media::stream_text::normalize(title);
    ++context.metadata_titles;
    const bool no_title = !title[0];
    if (no_title) std::snprintf(title, sizeof(title), "No track info");
    if (std::strcmp(title, context.last_title) == 0 ||
        !enabled_.load(std::memory_order_acquire) || context.revision != revision()) return;
    std::snprintf(context.last_title, sizeof(context.last_title), "%s", title);
    app::UiEvent event{};
    event.kind = app::UiEventKind::MetadataChanged;
    event.generation = context.ui_generation;
    if (no_title) event.text_id = app::TextId::NoTrackInfo;
    else std::snprintf(event.text, sizeof(event.text), "%s", title);
    app::post_ui(event);
    ESP_LOGI(kTag, "META: %s", title);
}

bool RadioStream::consumeIcy(DownloadContext& context, uint8_t* data, int length) {
    if (!context.metadata_interval) return consume(context, data, length);
    size_t offset = 0;
    const size_t available = static_cast<size_t>(length);
    while (offset < available) {
        if (context.audio_until_metadata) {
            const size_t count = std::min<size_t>(context.audio_until_metadata, available - offset);
            if (!consume(context, data + offset, static_cast<int>(count))) return false;
            context.audio_until_metadata -= static_cast<uint32_t>(count);
            offset += count;
        } else if (context.metadata_remaining) {
            const size_t count = std::min<size_t>(context.metadata_remaining, available - offset);
            const size_t stored = std::min(count, sizeof(context.metadata) - 1 - context.metadata_used);
            std::memcpy(context.metadata + context.metadata_used, data + offset, stored);
            context.metadata_used += stored;
            context.metadata_remaining -= static_cast<uint16_t>(count);
            offset += count;
            if (!context.metadata_remaining) {
                publishMetadata(context);
                context.audio_until_metadata = context.metadata_interval;
            }
        } else {
            context.metadata_remaining = static_cast<uint16_t>(data[offset++]) * 16;
            ++context.metadata_blocks;
            if (context.metadata_remaining) ++context.metadata_nonempty;
            context.metadata_used = 0;
            if (!context.metadata_remaining) context.audio_until_metadata = context.metadata_interval;
        }
    }
    return enabled_.load(std::memory_order_acquire) && context.revision == revision();
}

bool RadioStream::consume(DownloadContext& context, uint8_t* data, int length) {
    if (!context.track_vorbis_pages && !context.track_flac_pages) return decodePayload(context, data, length);
    size_t left = static_cast<size_t>(length);
    while (left) {
        if (context.ogg_payload_left) {
            const size_t count = std::min(left, context.ogg_payload_left);
            if (context.flac_tag_page) scanFlacTags(context, data, count);
            if (!decodePayload(context, data, count)) return false;
            context.ogg_payload_left -= count;
            data += count;
            left -= count;
            continue;
        }

        auto& header = context.ogg_header;
        auto& used = context.ogg_header_used;
        const size_t needed = used < 27 ? 27 : 27u + header[26];
        const size_t count = std::min(left, needed - used);
        std::memcpy(header + used, data, count);
        used += count;
        data += count;
        left -= count;
        if (used < 27 || used < 27u + header[26]) continue;
        if (std::memcmp(header, "OggS", 4) != 0 || header[4] != 0) {
            ESP_LOGE(kTag, "Ogg page header invalid: %02x %02x %02x %02x version=%u",
                     header[0], header[1], header[2], header[3], header[4]);
            return false;
        }

        // The Vorbis identification packet occupies its own 30-byte page.
        // Reset before feeding any bytes of the next song to the old parser.
        if (context.track_vorbis_pages && header[5] == 2 && header[26] == 1 && header[27] == 30 &&
            readLe32(header + 18) == 0) {
            const uint32_t serial = readLe32(header + 14);
            if (context.vorbis_serial_known && serial != context.vorbis_serial) {
                if (esp_audio_simple_dec_reset(context.decoder) != ESP_AUDIO_ERR_OK) return false;
                context.compressed_used = 0;
                context.audio_bytes_without_pcm = 0;
                context.format_ready = false;
                ESP_LOGI(kTag, "new Vorbis logical stream: %08lx",
                         static_cast<unsigned long>(serial));
            }
            context.vorbis_serial = serial;
            context.vorbis_serial_known = true;
        }
        if (context.track_flac_pages) {
            const uint32_t serial = readLe32(header + 14);
            if ((header[5] & 2) && header[26] && header[27] == 51) {
                context.flac_serial = serial;
                context.flac_headers = true;
                context.packet_bytes = 0;
            }
            context.flac_tag_page = context.flac_headers && serial == context.flac_serial;
            context.lace_index = 0;
            context.lace_offset = 0;
        }
        for (size_t i = 27; i < used; ++i) context.ogg_payload_left += header[i];
        if (!decodePayload(context, header, used)) return false;
        used = 0;
    }
    return true;
}

// Ogg lacing terminates a packet with a segment shorter than 255 bytes.
void RadioStream::scanFlacTags(DownloadContext& c, const uint8_t* data, size_t length) {
    constexpr size_t limit = 128 * 1024;
    while (c.flac_headers && c.lace_index < c.ogg_header[26]) {
        const size_t segment = c.ogg_header[27 + c.lace_index];
        const size_t count = std::min(length, segment - c.lace_offset);
        if (!count && c.lace_offset < segment) break;
        if (!c.packet_bytes && count) c.packet_type = data[0];
        if ((c.packet_type & 0x7f) == 4 && count && c.packet_bytes + count <= limit) {
            const size_t needed = c.packet_bytes + count;
            if (needed > c.comment_capacity) {
                const size_t capacity = std::min(limit, std::max(needed, std::max<size_t>(256, 2 * c.comment_capacity)));
                auto* buffer = static_cast<uint8_t*>(heap_caps_realloc(c.comment_packet, capacity, MALLOC_CAP_SPIRAM));
                if (buffer) {
                    c.comment_packet = buffer;
                    c.comment_capacity = capacity;
                } else {
                    c.packet_type = 0x7e; // Skip this packet after allocation failure.
                }
            }
            if (needed <= c.comment_capacity) std::memcpy(c.comment_packet + c.packet_bytes, data, count);
        }
        c.packet_bytes += count;
        c.lace_offset += count;
        data += count;
        length -= count;
        if (c.lace_offset != segment) break;
        ++c.lace_index;
        c.lace_offset = 0;
        if (segment == 255) continue;
        if ((c.packet_type & 0x7f) == 4 && c.packet_bytes >= 4 && c.packet_bytes <= c.comment_capacity) {
            const auto* p = c.comment_packet;
            LocalMetadata tags{};
            const size_t size = (size_t(p[1]) << 16) | (size_t(p[2]) << 8) | p[3];
            if (size == c.packet_bytes - 4) {
                parseVorbisComments(p + 4, size, tags);
                // Some broadcasters put both fields in TITLE and omit ARTIST.
                if (!tags.artist[0]) {
                    char* separator = std::strstr(tags.title, " - ");
                    if (separator && separator != tags.title && separator[3]) {
                        *separator = 0;
                        std::snprintf(tags.artist, sizeof(tags.artist), "%s", tags.title);
                        std::memmove(tags.title, separator + 3, std::strlen(separator + 3) + 1);
                    }
                }
                const bool tagged = tags.artist[0] || tags.title[0];
                if ((tagged || c.flac_tag_published) && c.revision == revision() && enabled_.load()) {
                    app::UiEvent event{};
                    event.kind = app::UiEventKind::MetadataChanged;
                    event.generation = c.ui_generation;
                    event.metadata_structured = true;
                    if (!tagged) event.text_id = app::TextId::NoTrackInfo;
                    std::snprintf(event.text, sizeof(event.text), "%s", tags.artist);
                    std::snprintf(event.secondary_text, sizeof(event.secondary_text), "%s", tags.title);
                    app::post_ui(event);
                    c.flac_tag_published = tagged;
                }
            }
        }
        if (c.packet_type & 0x80) c.flac_headers = false;
        c.packet_bytes = 0;
    }
}

bool RadioStream::decodePayload(DownloadContext& context, uint8_t* data, size_t length) {
    context.audio_bytes_without_pcm += length;
    const size_t needed = context.compressed_used + length;
    if (needed > kMaxCompressedBufferBytes) {
        ESP_LOGE(kTag, "%s compressed input stalled at %u bytes",
                 codecName(context.decoder_type), static_cast<unsigned>(context.compressed_used));
        return false;
    }
    if (needed > context.compressed_capacity) {
        size_t capacity = context.compressed_capacity ? context.compressed_capacity : 8192;
        while (capacity < needed) capacity *= 2;
        auto* resized = static_cast<uint8_t*>(heap_caps_realloc(
            context.compressed, capacity, MALLOC_CAP_SPIRAM));
        if (!resized) {
            context.decode_error = app::TextId::NotEnoughPsram;
            ESP_LOGE(kTag, "%s compressed input allocation failed: %u bytes",
                     codecName(context.decoder_type), static_cast<unsigned>(capacity));
            return false;
        }
        context.compressed = resized;
        context.compressed_capacity = capacity;
    }
    std::memcpy(context.compressed + context.compressed_used, data, length);
    context.compressed_used = needed;
    esp_audio_simple_dec_raw_t raw{};
    raw.buffer = context.compressed;
    raw.len = static_cast<uint32_t>(context.compressed_used);
    const auto publish_format = [&](uint32_t rate, uint8_t channels, uint8_t bits, uint32_t bitrate) {
        app::UiEvent format{};
        format.kind = app::UiEventKind::AudioFormatChanged;
        format.generation = context.ui_generation;
        format.sample_rate_hz = rate;
        format.bitrate_bps = bitrate;
        stream_bitrate_bps_.store(bitrate, std::memory_order_release);
        format.channels = channels;
        format.bits_per_sample = bits;
        std::snprintf(format.text, sizeof(format.text), "%s",
                      context.format_name[0] ? context.format_name
                             : codecName(context.decoder_type));
        app::post_ui(format);
    };
    unsigned output_without_input = 0;
    while (raw.len && enabled_.load(std::memory_order_acquire) &&
           context.revision == revision()) {
        esp_audio_simple_dec_out_t out{};
        out.buffer = context.decoded;
        out.len = context.decoded_capacity;
        const int64_t decode_started = esp_timer_get_time();
        esp_audio_err_t result = esp_audio_simple_dec_process(context.decoder, &raw, &out);
        if (result == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
            if (out.needed_size <= context.decoded_capacity ||
                out.needed_size > kMaxDecodedBufferBytes) {
                ESP_LOGE(kTag, "%s PCM block too large: %lu bytes",
                         codecName(context.decoder_type),
                         static_cast<unsigned long>(out.needed_size));
                return false;
            }
            auto* resized = static_cast<uint8_t*>(heap_caps_realloc(
                context.decoded, out.needed_size, MALLOC_CAP_SPIRAM));
            if (!resized) {
                context.decode_error = app::TextId::NotEnoughPsram;
                ESP_LOGE(kTag, "%s PCM buffer allocation failed: %lu bytes",
                         codecName(context.decoder_type),
                         static_cast<unsigned long>(out.needed_size));
                return false;
            }
            context.decoded = resized;
            context.decoded_capacity = out.needed_size;
            out = {};
            out.buffer = context.decoded;
            out.len = context.decoded_capacity;
            result = esp_audio_simple_dec_process(context.decoder, &raw, &out);
        }
        context.decode_us += esp_timer_get_time() - decode_started;
        if (result != ESP_AUDIO_ERR_OK) {
            if (result == ESP_AUDIO_ERR_MEM_LACK) context.decode_error = app::TextId::RadioMemoryLow;
            if (result == ESP_AUDIO_ERR_NOT_SUPPORT) context.decode_error = app::TextId::UnsupportedStream;
            ESP_LOGE(kTag, "%s decode failed: %d", codecName(context.decoder_type),
                     static_cast<int>(result));
            return false;
        }
        if (!context.format_ready || context.estimate_flac_bitrate) context.bitrate_window_bytes += raw.consumed;
        if (out.decoded_size) {
            context.audio_bytes_without_pcm = 0;
            context.last_pcm_us = esp_timer_get_time();
            esp_audio_simple_dec_info_t info{};
            const bool have_info = esp_audio_simple_dec_get_info(context.decoder, &info) == ESP_AUDIO_ERR_OK;
            const bool packed24 = info.bits_per_sample == 24 &&
                (context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_WAV ||
                 std::strcmp(context.format_name, "FLAC") == 0);
            if (!have_info || (info.bits_per_sample != 16 && !packed24) || (info.channel != 1 && info.channel != 2) ||
                info.sample_rate < 8000 || info.sample_rate > 96000) {
                context.decode_error = app::TextId::UnsupportedStream;
                ESP_LOGE(kTag, "unsupported %s PCM format: %lu Hz, %u ch, %u bits",
                         codecName(context.decoder_type),
                         static_cast<unsigned long>(info.sample_rate), info.channel,
                         info.bits_per_sample);
                return false;
            }
            if (!context.format_ready) {
                info.bitrate = decoderBitrateBps(context.decoder_type, info.bitrate);
                if (!info.bitrate) info.bitrate = context.icy_bitrate_kbps * 1000U;
                if (info.bitrate) context.stream_kbps = info.bitrate / 1000U;
                if (context.sample_rate != info.sample_rate || context.pcm_channels != info.channel) {
                    output_.setStreamRate(info.sample_rate);
                    if (context.loudness) context.loudness->reset(info.sample_rate, info.channel);
                    const float initial_gain = context.learned_gain_available
                        ? std::pow(10.0f,
                                   static_cast<float>(context.learned_gain_tenths_db) / 200.0f)
                        : 0.25f;
                    context.gain.reset(info.sample_rate, initial_gain);
                }
                ESP_LOGI(kTag, "decoded %s: %lu Hz, %u ch, %lu kbps",
                         context.format_name[0] ? context.format_name
                                                : codecName(context.decoder_type),
                         static_cast<unsigned long>(info.sample_rate), info.channel,
                         static_cast<unsigned long>(info.bitrate / 1000));
                context.estimate_flac_bitrate = !info.bitrate &&
                    (context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC ||
                     std::strcmp(context.format_name, "FLAC") == 0);
                publish_format(info.sample_rate, info.channel, info.bits_per_sample, info.bitrate);
                if (!context.sample_rate) {
                    status(context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_AAC
                        ? app::TextId::AacDecodedBuffering
                        : context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC ||
                          std::strcmp(context.format_name, "FLAC") == 0
                            ? app::TextId::FlacDecodedBuffering
                        : context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_OGG
                            ? app::TextId::OggDecodedBuffering
                        : context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_WAV
                            ? app::TextId::WavDecodedBuffering
                            : app::TextId::Mp3DecodedBuffering);
                }
                context.format_ready = true;
                context.sample_rate = info.sample_rate;
                context.pcm_channels = info.channel;
                if (context.seek_base_position_ms) {
                    context.frames = static_cast<uint32_t>(
                        static_cast<uint64_t>(context.seek_base_position_ms) *
                        context.sample_rate / 1000ULL);
                    ESP_LOGI(kTag, "DLNA range timeline base: %lu ms",
                             static_cast<unsigned long>(
                                 context.seek_base_position_ms));
                }
            }
            const size_t sample_bytes = info.bits_per_sample / 8;
            if (out.decoded_size % (sample_bytes * info.channel) != 0) {
                ESP_LOGE(kTag, "%s PCM block has incomplete frame",
                         codecName(context.decoder_type));
                return false;
            }
            const size_t samples = out.decoded_size / sample_bytes;
            if (packed24) compactPcm24To16(out.buffer, samples);
            const auto* source = reinterpret_cast<const int16_t*>(out.buffer);
            const size_t frame_count = samples / info.channel;
            if (context.estimate_flac_bitrate) {
                context.bitrate_window_frames += frame_count;
                if (context.bitrate_window_frames >= 5U * info.sample_rate) {
                    const uint64_t bytes = context.bitrate_window_bytes;
                    const uint32_t bps = bytes * 8ULL * info.sample_rate / context.bitrate_window_frames;
                    publish_format(info.sample_rate, info.channel, info.bits_per_sample, bps);
                    if (bps) context.stream_kbps = bps / 1000U;
                    context.bitrate_window_bytes = 0;
                    context.bitrate_window_frames = 0;
                }
            }
            size_t skipped_frames = 0;
            if (context.media_source ==
                    app::ui_contract::MediaSource::Dlna &&
                context.sample_rate && context.start_position_ms) {
                const uint64_t target_frames =
                    static_cast<uint64_t>(context.start_position_ms) *
                    context.sample_rate / 1000ULL;
                if (context.frames < target_frames) {
                    skipped_frames = static_cast<size_t>(std::min<uint64_t>(
                        frame_count, target_frames - context.frames));
                    context.frames += static_cast<uint32_t>(skipped_frames);
                }
                if (context.frames >= target_frames) {
                    ESP_LOGI(kTag, "DLNA resume point reached at %lu ms",
                             static_cast<unsigned long>(
                                 context.start_position_ms));
                    context.start_position_ms = 0;
                }
            }
            const auto* audible_source =
                source + skipped_frames * info.channel;
            const size_t audible_frames = frame_count - skipped_frames;
            const size_t stereo_bytes =
                audible_frames * 2 * sizeof(int16_t);
            if (audible_frames && context.loudness) {
                const int64_t loudness_started = esp_timer_get_time();
                context.loudness->processInterleaved16(
                    audible_source, audible_frames, info.channel);
                context.loudness_us += esp_timer_get_time() - loudness_started;
            }
            if (stereo_bytes > context.stereo_capacity) {
                if (stereo_bytes > kMaxStereoBufferBytes) {
                    ESP_LOGE(kTag, "%s stereo PCM block too large: %u bytes",
                             codecName(context.decoder_type), static_cast<unsigned>(stereo_bytes));
                    return false;
                }
                auto* resized = static_cast<int16_t*>(heap_caps_realloc(
                    context.stereo, stereo_bytes, MALLOC_CAP_SPIRAM));
                if (!resized) {
                    context.decode_error = app::TextId::NotEnoughPsram;
                    ESP_LOGE(kTag, "%s stereo PCM allocation failed: %u bytes",
                             codecName(context.decoder_type), static_cast<unsigned>(stereo_bytes));
                    return false;
                }
                context.stereo = resized;
                context.stereo_capacity = stereo_bytes;
            }
            if (audible_frames) {
                const int64_t gain_started = esp_timer_get_time();
                context.gain.processInterleaved16(
                    audible_source, audible_frames, info.channel,
                    context.stereo);
                context.gain_us += esp_timer_get_time() - gain_started;
                const int64_t push_started = esp_timer_get_time();
                const bool pushed = output_.pushStereoPcm(
                    context.stereo, stereo_bytes, context.output_epoch);
                context.pcm_wait_us += esp_timer_get_time() - push_started;
                if (!pushed) {
                    context.decode_error = app::TextId::RadioOutputFailed;
                    return false;
                }
                context.frames += static_cast<uint32_t>(audible_frames);
            }
            context.decoded_bytes += out.decoded_size;
            if (context.media_source ==
                    app::ui_contract::MediaSource::Dlna &&
                context.sample_rate && context.duration_ms) {
                const uint32_t position_ms = static_cast<uint32_t>(
                    std::min<uint64_t>(
                        static_cast<uint64_t>(context.frames) * 1000ULL /
                            context.sample_rate,
                        context.duration_ms));
                dlna_position_ms_.store(position_ms,
                                        std::memory_order_release);
                const uint32_t second = position_ms / 1000;
                if (!context.start_position_ms &&
                    second != context.last_progress_second) {
                    context.last_progress_second = second;
                    app::UiEvent progress{};
                    progress.kind = app::UiEventKind::PlaybackProgress;
                    progress.generation = context.ui_generation;
                    progress.position_ms = position_ms;
                    progress.duration_ms = context.duration_ms;
                    app::post_ui(progress);
                }
            }
            const int64_t now = esp_timer_get_time();
            if (now - context.last_log >= 5000000) {
                const uint32_t input_bytes = context.input_bytes.load(std::memory_order_relaxed);
                const uint32_t input_delta = input_bytes - context.last_log_input_bytes;
                const uint32_t net_kbps = static_cast<uint32_t>(
                    static_cast<uint64_t>(input_delta) * 8000 / (now - context.last_log));
                const uint32_t network_bytes = context.network_stream
                    ? static_cast<uint32_t>(xStreamBufferBytesAvailable(context.network_stream)) : 0;
                const uint32_t network_peak = context.network_high_water_bytes.exchange(
                    network_bytes, std::memory_order_relaxed);
                const uint32_t read_gap = context.worst_read_gap_ms.exchange(
                    0, std::memory_order_relaxed);
                const uint64_t read_us = context.http_read_us.exchange(
                    0, std::memory_order_relaxed);
                const uint32_t read_count = context.http_reads.exchange(
                    0, std::memory_order_relaxed);
                const uint64_t network_wait_us = context.network_wait_us.exchange(
                    0, std::memory_order_relaxed);
                const uint32_t eagain = context.http_eagain.exchange(
                    0, std::memory_order_relaxed);
                ESP_LOGI(kTag, "%s frames=%lu decoded=%lu KiB net=%lu kbps netbuf=%lu/%u peak=%lu gap_max=%lu ms read=%llu ms reads=%lu avg=%lu B netwait=%llu ms dec=%llu ms meter=%llu ms level=%llu ms pcmwait=%llu ms eagain=%lu rssi=%d wifi_drops=%lu bcn_to=%lu reconnects=%lu stack_hwm=%u",
                         codecName(context.decoder_type),
                         static_cast<unsigned long>(context.frames),
                         static_cast<unsigned long>(context.decoded_bytes / 1024),
                         static_cast<unsigned long>(net_kbps),
                         static_cast<unsigned long>(network_bytes),
                         static_cast<unsigned>(context.network_capacity),
                         static_cast<unsigned long>(network_peak),
                         static_cast<unsigned long>(read_gap),
                         static_cast<unsigned long long>(read_us / 1000),
                         static_cast<unsigned long>(read_count),
                         static_cast<unsigned long>(read_count ? input_delta / read_count : 0),
                         static_cast<unsigned long long>(network_wait_us / 1000),
                         static_cast<unsigned long long>(context.decode_us / 1000),
                         static_cast<unsigned long long>(context.loudness_us / 1000),
                         static_cast<unsigned long long>(context.gain_us / 1000),
                         static_cast<unsigned long long>(context.pcm_wait_us / 1000),
                         static_cast<unsigned long>(eagain),
                         static_cast<int>(wifi_.stationRssi()),
                         static_cast<unsigned long>(wifi_.disconnectCount()),
                         static_cast<unsigned long>(wifi_.beaconTimeoutCount()),
                         static_cast<unsigned long>(context.reconnects.load(std::memory_order_relaxed)),
                         static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
                if (context.loudness) {
                    const LoudnessMeter::Snapshot loudness = context.loudness->takeSnapshot(
                        kLoudnessProbeTargetLufs);
                    if (loudness.integrated_valid) {
                        float target_gain_db = std::clamp(
                            loudness.recommended_gain_db,
                            kLoudnessMinimumGainDb, kLoudnessMaximumGainDb);
                        if (loudness.stream_peak_valid) {
                            target_gain_db = std::min(
                                target_gain_db,
                                kLimiterCeilingDbfs - loudness.stream_peak_dbfs);
                        }
                        context.gain.setTargetGainDb(target_gain_db);
                        const int16_t target_tenths = static_cast<int16_t>(std::lround(
                            std::clamp(target_gain_db,
                                       kLoudnessMinimumGainDb,
                                       kLoudnessMaximumGainDb) * 10.0f));
                        const bool materially_changed = !context.learned_gain_available ||
                            std::abs(static_cast<int>(target_tenths) -
                                     static_cast<int>(context.learned_gain_tenths_db)) >=
                                kProfileSaveDifferenceTenthsDb;
                        if (loudness.gated_blocks >= kMinimumProfileGatedBlocks &&
                            materially_changed &&
                            (context.last_profile_save_us == 0 ||
                             now - context.last_profile_save_us >= kProfileSaveIntervalUs) &&
                            loudness_profiles_.update(
                                context.media_source,
                                context.profile_identity, target_tenths)) {
                            context.learned_gain_available = true;
                            context.learned_gain_tenths_db = target_tenths;
                            context.last_profile_save_us = now;
                        }
                    }
                    const LoudnessGain::Status gain = context.gain.takeStatus();
                    if (loudness.integrated_valid) {
                        ESP_LOGI(kLoudnessTag,
                                 "M=%.1f S=%.1f I=%.1f LUFS peak=%.1f max=%.1f dBFS raw=%+.1f target=%+.1f gain=%+.1f dB limiter=%.1f dB frames=%lu blocks=%lu",
                                 loudness.momentary_valid ? loudness.momentary_lufs : -99.0f,
                                 loudness.short_term_valid ? loudness.short_term_lufs : -99.0f,
                                 loudness.integrated_lufs,
                                 loudness.peak_valid ? loudness.sample_peak_dbfs : -99.0f,
                                 loudness.stream_peak_valid ? loudness.stream_peak_dbfs : -99.0f,
                                 loudness.recommended_gain_db,
                                 gain.target_gain_db,
                                 gain.current_gain_db,
                                 gain.maximum_limiter_reduction_db,
                                 static_cast<unsigned long>(gain.limiter_active_frames),
                                 static_cast<unsigned long>(loudness.gated_blocks));
                    }
                }
                if (context.metadata_interval) {
                    ESP_LOGI(kTag, "ICY interval=%lu blocks=%lu nonempty=%lu titles=%lu",
                             static_cast<unsigned long>(context.metadata_interval),
                             static_cast<unsigned long>(context.metadata_blocks),
                             static_cast<unsigned long>(context.metadata_nonempty),
                             static_cast<unsigned long>(context.metadata_titles));
                }
                context.last_log = now;
                context.last_log_input_bytes = input_bytes;
                context.decode_us = 0;
                context.loudness_us = 0;
                context.gain_us = 0;
                context.pcm_wait_us = 0;
            }
            // At 96 kHz the FLAC + loudness + limiter path can otherwise keep
            // a core continuously runnable. A one-tick sleep every ~200 ms
            // still gives the idle task ample watchdog service time without
            // spending roughly a fifth of the decoder's wall time asleep.
            if (now >= context.next_cooperative_yield_us) {
                context.next_cooperative_yield_us = now + kDecoderYieldIntervalUs;
                vTaskDelay(1);
            }
        }
        if (raw.consumed > raw.len) {
            ESP_LOGE(kTag, "%s decoder consumed beyond input", codecName(context.decoder_type));
            return false;
        }
        if (raw.consumed == 0) {
            // Ogg can emit a cached PCM frame without consuming the current
            // input. If it emits nothing either, retain these bytes and append
            // the next HTTP chunk rather than discarding a partial page.
            if (out.decoded_size == 0) break;
            if (++output_without_input > 256) {
                ESP_LOGE(kTag, "%s decoder output loop stalled", codecName(context.decoder_type));
                return false;
            }
        } else {
            output_without_input = 0;
        }
        raw.buffer += raw.consumed;
        raw.len -= raw.consumed;
    }
    if (raw.len && raw.buffer != context.compressed) {
        std::memmove(context.compressed, raw.buffer, raw.len);
    }
    context.compressed_used = raw.len;
    return enabled_.load(std::memory_order_acquire) && context.revision == revision();
}

bool RadioStream::playOnce(const net::Station* station,
                           const net::dlna::PlaybackTrack* dlna_track,
                           size_t index, uint32_t selected_revision,
                           bool& completed, app::RadioFailure& failure) {
    completed = false;
    const bool is_dlna = dlna_track != nullptr;
    const char* source_url = is_dlna ? dlna_track->resource_url
                                     : station ? station->url : nullptr;
    const char* source_name = is_dlna ? dlna_track->title
                                      : station ? station->name : "";
    if (!source_url || !source_url[0]) {
        failure.reason = app::TextId::NoStationSelected;
        return false;
    }
    DownloadContext context{};
    esp_aac_dec_cfg_t aac_config = ESP_AAC_DEC_CONFIG_DEFAULT();
    aac_config.aac_plus_enable = true;
    context.revision = selected_revision;
    context.ui_generation = ui_generation_.load(std::memory_order_acquire);
    context.output_epoch = output_.epoch();
    context.media_source = is_dlna
        ? app::ui_contract::MediaSource::Dlna
        : app::ui_contract::MediaSource::Web;
    context.force_playlist_station_name = is_dlna || source_name[0] == '.';
    context.allow_icy_metadata = !is_dlna;
    context.duration_ms = is_dlna ? dlna_track->duration_ms : 0;
    context.start_position_ms = is_dlna
        ? std::min(dlna_position_ms_.load(std::memory_order_acquire),
                   context.duration_ms)
        : 0;
    context.profile_identity = app::playbackIdentity(source_url);
    context.learned_gain_available = loudness_profiles_.lookup(
        is_dlna ? app::ui_contract::MediaSource::Dlna
                : app::ui_contract::MediaSource::Web,
        context.profile_identity,
        context.learned_gain_tenths_db);
    if (context.learned_gain_available) {
        ESP_LOGI(kLoudnessTag, "learned gain restored: station=%u gain=%+.1f dB",
                 static_cast<unsigned>(index + 1),
                 static_cast<double>(context.learned_gain_tenths_db) / 10.0);
    }
    const net::ExternalMetadataSource metadata_source = station
        ? net::externalMetadataSource(*station)
        : net::ExternalMetadataSource{};
    context.external_metadata = metadata_source.id != nullptr;
    if (context.external_metadata) {
        ESP_LOGI(kMetadataTag, "station %u external META ID=%s",
                 static_cast<unsigned>(index + 1), metadata_source.stream_url ? "Icecast" : metadata_source.id);
    }
    app::UiEvent initial_metadata{};
    initial_metadata.kind = app::UiEventKind::MetadataChanged;
    initial_metadata.generation = context.ui_generation;
    if (is_dlna) {
        initial_metadata.metadata_structured = true;
        std::snprintf(initial_metadata.text, sizeof(initial_metadata.text),
                      "%s", dlna_track->artist);
        std::snprintf(initial_metadata.secondary_text,
                      sizeof(initial_metadata.secondary_text), "%s",
                      dlna_track->title);
    } else {
        initial_metadata.text_id = app::TextId::NoTrackInfo;
    }
    // The controller already publishes structured DLNA metadata while the
    // finite resource is selected (also while paused).  Reposting it here
    // would queue the same keyless artwork lookup twice.
    if (!is_dlna) app::post_ui(initial_metadata);
    context.decoded = static_cast<uint8_t*>(heap_caps_malloc(kDecodedBufferBytes, MALLOC_CAP_SPIRAM));
    context.stereo = static_cast<int16_t*>(heap_caps_malloc(kStereoBufferBytes, MALLOC_CAP_SPIRAM));
    uint8_t* network_storage = nullptr;
    auto* network_read_buffer = static_cast<uint8_t*>(
        heap_caps_malloc(kHttpReadBytes, MALLOC_CAP_SPIRAM));
    auto* decoder_input = static_cast<uint8_t*>(
        heap_caps_malloc(kHttpReadBytes, MALLOC_CAP_SPIRAM));
    void* loudness_storage = heap_caps_malloc(sizeof(LoudnessMeter), MALLOC_CAP_SPIRAM);
    if (loudness_storage) context.loudness = new (loudness_storage) LoudnessMeter();
    else ESP_LOGW(kLoudnessTag, "meter disabled: no PSRAM");
    context.decoded_capacity = kDecodedBufferBytes;
    context.stereo_capacity = kStereoBufferBytes;
    StaticStreamBuffer_t network_control{};
    stream_bitrate_bps_.store(0, std::memory_order_release);
    network_buffered_bytes_.store(0, std::memory_order_release);
    StaticSemaphore_t reader_stopped_control{};
    SemaphoreHandle_t reader_stopped = xSemaphoreCreateBinaryStatic(&reader_stopped_control);
    if (!context.decoded || !context.stereo ||
        !network_read_buffer || !decoder_input || !reader_stopped) {
        status(app::TextId::NotEnoughPsram);
        failure.reason = app::TextId::NotEnoughPsram;
        if (context.loudness) context.loudness->~LoudnessMeter();
        heap_caps_free(loudness_storage);
        heap_caps_free(context.decoded);
        heap_caps_free(context.stereo);
        heap_caps_free(network_storage);
        heap_caps_free(network_read_buffer);
        heap_caps_free(decoder_input);
        return false;
    }
    esp_http_client_config_t http_cfg{};
    http_cfg.url = source_url;
    http_cfg.event_handler = httpEvent; // Response headers only; never controls the read loop.
    http_cfg.user_data = &context;
    // perform() owns its read loop and ignores the ON_DATA handler's return value
    // in this ESP-IDF version. A live stream would therefore never stop after
    // selectStation() changes the revision. Drive bounded reads ourselves.
    http_cfg.timeout_ms = 2000;
    http_cfg.buffer_size = kHttpClientBufferBytes;
    http_cfg.disable_auto_redirect = true;
    http_cfg.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) failure.reason = app::TextId::RadioClientInitFailed;
    bool worked = false;
    bool natural_eof = false;
    bool seek_probe_complete = false;
    uint8_t seek_prefix[kHttpReadBytes]{};
    size_t seek_prefix_size = 0;
    if (client) {
        if (!is_dlna) esp_http_client_set_header(client, "Icy-MetaData", "1");
        status(is_dlna ? app::TextId::DlnaPlaying
                       : app::TextId::ConnectingToRadio);
        const char* end_reason = "connection ended";
        int code = 0;
        for (int redirect = 0; redirect <= kMaxRedirects; ++redirect) {
            if (!enabled_.load(std::memory_order_acquire) || selected_revision != revision()) {
                end_reason = "station changed";
                break;
            }
            context.content_type[0] = '\0';
            context.station_name[0] = '\0';
            context.metadata_interval = 0;
            context.icy_bitrate_kbps = 0;
            context.response_accepts_ranges = false;
            context.response_range_start = 0;
            context.response_range_total = 0;
            net::RadioServerAddresses addresses;
            esp_err_t open_result = is_dlna ? esp_http_client_open(client, 0) : addresses.open(client);
            while (open_result == ESP_ERR_HTTP_CONNECT && addresses.hasAlternative() &&
                   enabled_.load(std::memory_order_acquire) && selected_revision == revision()) {
                ESP_LOGW(kTag, "station %u connection failed; trying next DNS address",
                         static_cast<unsigned>(index + 1));
                esp_http_client_close(client);
                open_result = addresses.open(client);
            }
            if (open_result != ESP_OK) {
                int tls_error = 0, cert_flags = 0;
                esp_http_client_get_and_clear_last_tls_error(client, &tls_error, &cert_flags);
                if (addresses.lookupError() == EAI_MEMORY || open_result == ESP_ERR_NO_MEM) {
                    failure.reason = app::TextId::RadioMemoryLow;
                } else if (addresses.lookupError()) {
                    failure.reason = app::TextId::RadioDnsFailed;
                } else if (cert_flags) {
                    failure.reason = app::TextId::RadioCertificateFailed;
                }
                ESP_LOGW(kTag, "station %u HTTP open: %s", static_cast<unsigned>(index + 1),
                         esp_err_to_name(open_result));
                end_reason = "HTTP open failed";
                break;
            }
            const int64_t content_length = esp_http_client_fetch_headers(client);
            if (content_length < 0) {
                failure.reason = content_length == -ESP_ERR_HTTP_EAGAIN
                    ? app::TextId::RadioDataTimeout : app::TextId::RadioHeadersFailed;
                end_reason = "HTTP headers failed";
                break;
            }
            code = esp_http_client_get_status_code(client);
            if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
                failure.reason = app::TextId::RadioRedirectFailed;
                if (redirect == kMaxRedirects) {
                    end_reason = "too many redirects";
                    break;
                }
                // fetch_headers() may have cached the redirect's HTML body.
                // In this IDF version close() does not discard that cache, and
                // set_redirection() only clears it when host or port changes.
                // An HTTP -> HTTPS redirect on the same host/port would prepend
                // the cached HTML to the audio and shift every ICY boundary.
                if (content_length > 0) {
                    constexpr int64_t kMaxRedirectBodyBytes = 8 * 1024;
                    if (content_length > kMaxRedirectBodyBytes) {
                        end_reason = "redirect body too large";
                        break;
                    }
                    char discard[256];
                    int64_t remaining = content_length;
                    while (remaining > 0) {
                        const int wanted = static_cast<int>(std::min<int64_t>(
                            remaining, sizeof(discard)));
                        const int received = esp_http_client_read(client, discard, wanted);
                        if (received <= 0) break;
                        remaining -= received;
                    }
                    if (remaining) {
                        end_reason = "redirect body incomplete";
                        break;
                    }
                }
                esp_http_client_close(client);
                if (esp_http_client_set_redirection(client) != ESP_OK) {
                    end_reason = "redirect failed";
                    break;
                }
                ESP_LOGI(kTag, "station %u HTTP redirect %d", static_cast<unsigned>(index + 1),
                         redirect + 1);
                failure.reason = app::TextId::RadioConnectFailed;
                continue;
            }
            if (code != 200 && !(is_dlna && context.range_request_active &&
                                 code == 206)) {
                end_reason = "unsupported HTTP status";
                failure.http_status = code > 0 ? static_cast<uint16_t>(code) : 0;
                if (!failure.http_status) failure.reason = app::TextId::RadioHeadersFailed;
                else if (code == 404 || code == 410) failure.reason = app::TextId::RadioUrlMissing;
                else if (code == 401 || code == 403) failure.reason = app::TextId::RadioAccessDenied;
                else failure.reason = app::TextId::RadioHttpFailed;
                break;
            }
            if (is_dlna && !context.content_type[0] &&
                dlna_track->mime_type[0]) {
                std::snprintf(context.content_type,
                              sizeof(context.content_type), "%s",
                              dlna_track->mime_type);
            }
            // Resolve redirects and inspect the ordinary response first so we
            // know the complete resource length. Raw frame streams can jump
            // with pre-roll; WAV keeps its RIFF header and uses exact PCM
            // alignment. Other containers retain the safe fallback.
            if (is_dlna && code == 200 && !context.range_request_active &&
                !seek_probe_complete &&
                context.start_position_ms >= kDlnaRangeSeekMinimumMs &&
                context.duration_ms && content_length > 0) {
                seek_probe_complete = true;
                const uint64_t total = static_cast<uint64_t>(content_length);
                if (isWavResource(source_url, context.content_type)) {
                    // esp_http_client cannot safely reopen the same handle
                    // after only part of a response body was consumed (IDF's
                    // response buffer intentionally asserts on that state).
                    // Read the small RIFF header through a disposable ranged
                    // client and leave the playback handle body untouched.
                    char probe_url[net::dlna::kUrlCapacity]{};
                    const bool have_probe_url = esp_http_client_get_url(
                        client, probe_url, sizeof(probe_url)) == ESP_OK &&
                        probe_url[0];
                    esp_http_client_close(client);
                    int header_bytes = 0;
                    if (have_probe_url) {
                        esp_http_client_config_t probe_cfg = http_cfg;
                        probe_cfg.url = probe_url;
                        probe_cfg.event_handler = nullptr;
                        probe_cfg.user_data = nullptr;
                        probe_cfg.disable_auto_redirect = false;
                        esp_http_client_handle_t probe =
                            esp_http_client_init(&probe_cfg);
                        if (probe) {
                            char probe_range[48]{};
                            std::snprintf(probe_range, sizeof(probe_range),
                                          "bytes=0-%u",
                                          static_cast<unsigned>(
                                              sizeof(seek_prefix) - 1));
                            if (esp_http_client_set_header(
                                    probe, "Range", probe_range) == ESP_OK &&
                                esp_http_client_open(probe, 0) == ESP_OK &&
                                esp_http_client_fetch_headers(probe) >= 0) {
                                while (header_bytes <
                                       static_cast<int>(sizeof(seek_prefix))) {
                                    const int got = esp_http_client_read(
                                        probe,
                                        reinterpret_cast<char*>(seek_prefix) +
                                            header_bytes,
                                        static_cast<int>(sizeof(seek_prefix)) -
                                            header_bytes);
                                    if (got <= 0) break;
                                    header_bytes += got;
                                }
                            }
                            esp_http_client_cleanup(probe);
                        }
                    }
                    WavRangeInfo wav{};
                    const bool parsed = header_bytes > 0 &&
                        parseWavRangeInfo(seek_prefix,
                                          static_cast<size_t>(header_bytes), wav);
                    if (parsed) {
                        uint64_t byte_offset =
                            static_cast<uint64_t>(context.start_position_ms) *
                            wav.byte_rate / 1000ULL;
                        byte_offset -= byte_offset % wav.block_align;
                        if (byte_offset < wav.data_size) {
                            const uint64_t offset = wav.data_offset + byte_offset;
                            char range[64]{};
                            std::snprintf(range, sizeof(range), "bytes=%llu-",
                                          static_cast<unsigned long long>(offset));
                            if (esp_http_client_set_header(client, "Range", range) != ESP_OK) {
                                end_reason = "HTTP Range header failed";
                                break;
                            }
                            seek_prefix_size = static_cast<size_t>(wav.data_offset);
                            context.range_request_active = true;
                            context.range_timeline_exact = true;
                            context.requested_range_start = offset;
                            context.seek_base_position_ms = static_cast<uint32_t>(
                                byte_offset * 1000ULL / wav.byte_rate);
                            ESP_LOGI(kTag,
                                     "DLNA WAV range seek requested: target=%lu ms base=%lu ms byte=%llu/%llu header=%u",
                                     static_cast<unsigned long>(context.start_position_ms),
                                     static_cast<unsigned long>(
                                         context.seek_base_position_ms),
                                     static_cast<unsigned long long>(offset),
                                     static_cast<unsigned long long>(total),
                                     static_cast<unsigned>(seek_prefix_size));
                            continue;
                        }
                    }
                    seek_prefix_size = 0;
                    ESP_LOGW(kTag,
                             "DLNA WAV header is not seekable; using safe seek fallback");
                    // The header probe consumed bytes, so reopen the complete
                    // resource before using the old decode-and-discard path.
                    continue;
                }
                if (supportsApproximateDlnaRangeSeek(source_url,
                                                     context.content_type)) {
                    const uint32_t base_ms = context.start_position_ms >
                            kDlnaRangeSeekPrerollMs
                        ? context.start_position_ms - kDlnaRangeSeekPrerollMs : 0;
                    const uint64_t offset = static_cast<uint64_t>(base_ms) * total /
                                            context.duration_ms;
                    if (!base_ms || offset >= total) {
                        // Keep the full response that is already open.
                    } else {
                    char range[64]{};
                    std::snprintf(range, sizeof(range), "bytes=%llu-",
                                  static_cast<unsigned long long>(offset));
                    esp_http_client_close(client);
                    if (esp_http_client_set_header(client, "Range", range) != ESP_OK) {
                        end_reason = "HTTP Range header failed";
                        break;
                    }
                    context.range_request_active = true;
                    context.requested_range_start = offset;
                    context.seek_base_position_ms = base_ms;
                    ESP_LOGI(kTag,
                             "DLNA range seek requested: target=%lu ms base=%lu ms byte=%llu/%llu accept-ranges=%d",
                             static_cast<unsigned long>(context.start_position_ms),
                             static_cast<unsigned long>(base_ms),
                             static_cast<unsigned long long>(offset),
                             static_cast<unsigned long long>(total),
                             context.response_accepts_ranges);
                    continue;
                    }
                }
            }
            if (is_dlna && context.range_request_active) {
                if (code == 206 && context.response_range_total &&
                    context.response_range_start < context.response_range_total) {
                    // Use the server-confirmed byte boundary for the timeline
                    // base. This remains exact for CBR and is the safest
                    // bounded approximation for VBR without a container index.
                    if (!context.range_timeline_exact) {
                        context.seek_base_position_ms = static_cast<uint32_t>(
                            std::min<uint64_t>(
                                context.duration_ms,
                                context.response_range_start * context.duration_ms /
                                    context.response_range_total));
                    }
                    context.leading_id3_checked = true;
                    ESP_LOGI(kTag,
                             "DLNA range seek accepted: byte=%llu/%llu base=%lu ms",
                             static_cast<unsigned long long>(
                                 context.response_range_start),
                             static_cast<unsigned long long>(
                                 context.response_range_total),
                             static_cast<unsigned long>(
                                 context.seek_base_position_ms));
                } else if (code == 206) {
                    // A partial response without a verifiable Content-Range
                    // must not be assigned a guessed timeline. No body bytes
                    // were consumed yet, so safely reopen the full resource.
                    esp_http_client_close(client);
                    esp_http_client_delete_header(client, "Range");
                    context.seek_base_position_ms = 0;
                    context.range_request_active = false;
                    context.range_timeline_exact = false;
                    seek_prefix_size = 0;
                    ESP_LOGW(kTag,
                             "DLNA byte range was unverifiable; using safe seek fallback");
                    continue;
                } else {
                    // A non-compliant server may ignore Range and return the
                    // complete resource. Preserve the old decode-and-discard
                    // path instead of risking a false timeline.
                    context.seek_base_position_ms = 0;
                    context.range_request_active = false;
                    context.range_timeline_exact = false;
                    seek_prefix_size = 0;
                    ESP_LOGW(kTag,
                             "DLNA server ignored byte range; using safe seek fallback");
                }
            }
            if (context.station_name[0] &&
                !context.force_playlist_station_name) {
                app::UiEvent station_name{};
                station_name.kind = app::UiEventKind::StationNameChanged;
                station_name.generation = context.ui_generation;
                std::snprintf(station_name.text, sizeof(station_name.text),
                              "%s", context.station_name);
                app::post_ui(station_name);
                ESP_LOGI(kMetadataTag, "ICY station: %s", context.station_name);
            }
            context.audio_until_metadata = context.metadata_interval;
            if (context.metadata_interval) {
                ESP_LOGI(kTag, "station %u ICY metadata interval: %lu bytes",
                         static_cast<unsigned>(index + 1),
                         static_cast<unsigned long>(context.metadata_interval));
            }

            // Allocate after the final response headers, before starting the reader.
            // High-rate stations need seconds of compressed audio to bridge delivery gaps.
            const bool possible_unrated_flac = !is_dlna && !context.icy_bitrate_kbps &&
                (containsIgnoreCase(context.content_type, "ogg") ||
                 containsIgnoreCase(context.content_type, "flac") ||
                 containsIgnoreCase(context.content_type, "octet-stream") ||
                 !context.content_type[0] || containsIgnoreCase(source_url, "flac") ||
                 containsIgnoreCase(source_url, ".ogg"));
            const bool high_rate = !is_dlna &&
                (context.icy_bitrate_kbps >= kHighRateStreamKbps || possible_unrated_flac);
            size_t prefill_target = context.external_metadata
                ? metadataPrefillBytes(context.icy_bitrate_kbps) : kNetworkPrefillTargetBytes;
            if (high_rate && context.icy_bitrate_kbps) {
                prefill_target = std::min(
                    bytesForMs(context.icy_bitrate_kbps, kHighRateStartupMs),
                    kMaxNetworkStreamBytes - kHttpReadBytes);
            }
            context.network_capacity = std::max(kNetworkStreamBytes, prefill_target + kHttpReadBytes);
            if (high_rate) {
                const size_t reserve = context.icy_bitrate_kbps
                    ? bytesForMs(context.icy_bitrate_kbps, kHighRateBufferMs)
                    : kMaxNetworkStreamBytes;
                context.network_capacity = std::max(
                    context.network_capacity,
                    std::min(reserve, kMaxNetworkStreamBytes) + kHttpReadBytes);
            }
            network_storage = static_cast<uint8_t*>(
                heap_caps_malloc(context.network_capacity + 1, MALLOC_CAP_SPIRAM));
            if (!network_storage &&
                context.network_capacity > kUnknownFlacReserveBytes + kHttpReadBytes) {
                ESP_LOGW(kTag, "compressed reserve of %u bytes unavailable; trying %u",
                         static_cast<unsigned>(context.network_capacity),
                         static_cast<unsigned>(kUnknownFlacReserveBytes + kHttpReadBytes));
                context.network_capacity = kUnknownFlacReserveBytes + kHttpReadBytes;
                prefill_target = std::min(prefill_target, kUnknownFlacReserveBytes);
                network_storage = static_cast<uint8_t*>(
                    heap_caps_malloc(context.network_capacity + 1, MALLOC_CAP_SPIRAM));
            }
            if (!network_storage && context.network_capacity > kNetworkStreamBytes) {
                context.network_capacity = kNetworkStreamBytes;
                prefill_target = std::min(prefill_target, kNetworkStreamBytes - kHttpReadBytes);
                network_storage = static_cast<uint8_t*>(
                    heap_caps_malloc(kNetworkStreamBytes + 1, MALLOC_CAP_SPIRAM));
            }
            if (!network_storage) {
                context.failed = true;
                failure.reason = app::TextId::NotEnoughPsram;
                end_reason = "network buffer allocation failed";
                break;
            }
            context.network_stream = xStreamBufferCreateStatic(
                context.network_capacity, 1, network_storage, &network_control);
            if (seek_prefix_size) {
                const size_t injected = xStreamBufferSend(
                    context.network_stream, seek_prefix, seek_prefix_size, 0);
                if (injected != seek_prefix_size) {
                    end_reason = "WAV seek header injection failed";
                    context.failed = true;
                    break;
                }
                network_buffered_bytes_.store(
                    static_cast<uint32_t>(injected), std::memory_order_release);
                ESP_LOGI(kTag, "DLNA WAV seek header injected: %u bytes",
                         static_cast<unsigned>(injected));
            }

            StaticQueue_t splice_queue_control{};
            alignas(StreamSplice) uint8_t splice_queue_storage[kMaxPendingSplices * sizeof(StreamSplice)];
            const QueueHandle_t splices = xQueueCreateStatic(
                kMaxPendingSplices, sizeof(StreamSplice), splice_queue_storage,
                &splice_queue_control);
            uint64_t consumed_bytes = 0;
            bool spliced_decoder = false;
            NetworkReaderContext reader{};
            reader.allow_reconnect = !is_dlna;
            reader.splices = splices;
            reader.written_bytes = seek_prefix_size;
            reader.owner = this;
            reader.download = &context;
            reader.client = client;
            reader.stream = context.network_stream;
            reader.stopped = reader_stopped;
            reader.read_buffer = network_read_buffer;
            reader.read_capacity = kHttpReadBytes;
            reader.revision = selected_revision;
            TaskHandle_t reader_task = nullptr;
            context.last_log = esp_timer_get_time();
            context.last_log_input_bytes = context.input_bytes.load(std::memory_order_relaxed);
            const BaseType_t task_result = xTaskCreatePinnedToCoreWithCaps(
                networkTaskEntry, "radio_http", kNetworkTaskStackBytes, &reader, 5,
                &reader_task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (task_result != pdPASS) {
                failure.reason = app::TextId::RadioMemoryLow;
                ESP_LOGE(kTag, "HTTP reader task allocation failed");
                context.failed = true;
                end_reason = "HTTP reader task allocation failed";
                break;
            }

            ESP_LOGI(kTag, "split stream pipeline ready: compressed=%u bytes read=%u bytes "
                     "prefill=%u icy_br=%lu kbps content-type=%s rssi=%d",
                     static_cast<unsigned>(context.network_capacity),
                     static_cast<unsigned>(kHttpReadBytes),
                     static_cast<unsigned>(prefill_target),
                     static_cast<unsigned long>(context.icy_bitrate_kbps),
                     context.content_type[0] ? context.content_type : "unspecified",
                     static_cast<int>(wifi_.stationRssi()));
            uint32_t observed_underruns = output_.underrunCount();
            bool network_prefill_needed = true;
            // High-rate startup must also cover the PCM queue that the first
            // decoded audio fills (about 1.4 s at 48 kHz), so it waits 3 s.
            const size_t startup_limit = context.network_capacity - kHttpReadBytes;
            const size_t flac_startup_bytes = context.icy_bitrate_kbps
                ? std::min(bytesForMs(context.icy_bitrate_kbps,
                                      context.icy_bitrate_kbps >= kHighRateStreamKbps
                                          ? kHighRateStartupMs : 1500),
                           startup_limit)
                : std::min(std::max(kUnknownFlacStartupBytes,
                                    bytesForMs(kUnratedLosslessKbps, kHighRateStartupMs)),
                           startup_limit);
            // Until the first audio block identifies the codec, wait only for
            // the smaller of the ordinary and FLAC startup reserves.
            const size_t probe_target = is_dlna ? prefill_target : std::min(prefill_target, flac_startup_bytes);
            const int64_t startup_us = esp_timer_get_time();
            int64_t last_underrun_us = 0;
            const auto waitForNetworkReserve = [&](const char* reason, size_t target, int64_t previous_wait_us = 0) {
                status(app::TextId::NetworkBuffering);
                const int64_t started = esp_timer_get_time();
                ESP_LOGI(kTag,
                         "network prefill started: reason=%s target=%u minimum=%u "
                         "netbuf=%u gap_max=%lu ms rssi=%d wifi_drops=%lu wifi_reason=%u",
                         reason, static_cast<unsigned>(target),
                         static_cast<unsigned>(kNetworkPrefillMinimumBytes),
                         static_cast<unsigned>(
                             xStreamBufferBytesAvailable(context.network_stream)),
                         static_cast<unsigned long>(
                             context.worst_read_gap_ms.load(std::memory_order_relaxed)),
                         static_cast<int>(wifi_.stationRssi()),
                         static_cast<unsigned long>(wifi_.disconnectCount()),
                         static_cast<unsigned>(wifi_.lastDisconnectReason()));
                while (enabled_.load(std::memory_order_acquire) &&
                       selected_revision == revision()) {
                    const size_t available =
                        xStreamBufferBytesAvailable(context.network_stream);
                    const int64_t elapsed = esp_timer_get_time() - started;
                    if (available >= target ||
                        (elapsed + previous_wait_us >= kNetworkPrefillMaximumWaitUs &&
                         available >= kNetworkPrefillMinimumBytes) ||
                        (reader.done.load(std::memory_order_acquire) && available > 0)) {
                        ESP_LOGI(kTag,
                                 "network prefill complete: reason=%s bytes=%u elapsed=%lld ms",
                                 reason, static_cast<unsigned>(available),
                                 static_cast<long long>(elapsed / 1000));
                        return true;
                    }
                    if (reader.done.load(std::memory_order_acquire)) return false;
                    vTaskDelay(pdMS_TO_TICKS(20));
                }
                return false;
            };
            while (enabled_.load(std::memory_order_acquire) &&
                   selected_revision == revision()) {
                const uint32_t current_underruns = output_.underrunCount();
                if (current_underruns != observed_underruns) {
                    observed_underruns = current_underruns;
                    network_prefill_needed = true;
                }
                if (network_prefill_needed) {
                    const char* reason = context.format_ready ? "underrun" : "startup";
                    size_t target = !context.decoder ? probe_target : prefill_target;
                    if (context.format_ready && high_rate) {
                        // Refill in seconds of audio. A second underrun on the
                        // same connection within a minute asks for a deeper reserve.
                        const int64_t now = esp_timer_get_time();
                        const bool repeated = last_underrun_us != 0 &&
                            now - last_underrun_us < kRepeatUnderrunWindowUs;
                        last_underrun_us = now;
                        const uint32_t kbps = context.stream_kbps ? context.stream_kbps
                            : context.icy_bitrate_kbps ? context.icy_bitrate_kbps
                            : kUnratedLosslessKbps;
                        target = std::min(
                            bytesForMs(kbps, repeated ? kHighRateRepeatRefillMs
                                                      : kHighRateRefillMs),
                            context.network_capacity - kHttpReadBytes);
                        if (repeated) reason = "repeated underrun";
                    }
                    if (!waitForNetworkReserve(reason, target)) {
                        if (reader.done.load(std::memory_order_acquire)) failure.reason = reader.failure_reason;
                        end_reason = reader.done.load(std::memory_order_acquire)
                            ? reader.end_reason : "network prefill interrupted";
                        break;
                    }
                    network_prefill_needed = false;
                    observed_underruns = output_.underrunCount();
                }
                // Never read across a background-reconnect boundary: the
                // decoder must restart exactly where the new connection begins.
                size_t receive_limit = kHttpReadBytes;
                StreamSplice splice{};
                if (xQueuePeek(splices, &splice, 0) == pdTRUE) {
                    if (consumed_bytes >= splice.offset) {
                        xQueueReceive(splices, &splice, 0);
                        restartStreamParsing(context, splice);
                        spliced_decoder = true;
                        continue;
                    }
                    receive_limit = static_cast<size_t>(std::min<uint64_t>(
                        receive_limit, splice.offset - consumed_bytes));
                }
                const size_t bytes = xStreamBufferReceive(
                    context.network_stream, decoder_input, receive_limit,
                    pdMS_TO_TICKS(100));
                consumed_bytes += bytes;
                network_buffered_bytes_.store(
                    static_cast<uint32_t>(
                        xStreamBufferBytesAvailable(context.network_stream)),
                    std::memory_order_release);
                if (bytes) {
                    size_t audio_offset = 0;
                    if (!context.leading_id3_checked && bytes >= 10) {
                        context.leading_id3_checked = true;
                        const uint8_t* tag = decoder_input;
                        if (std::memcmp(tag, "ID3", 3) == 0 &&
                            !(tag[6] & 0x80) && !(tag[7] & 0x80) &&
                            !(tag[8] & 0x80) && !(tag[9] & 0x80)) {
                            const size_t payload =
                                (static_cast<size_t>(tag[6]) << 21) |
                                (static_cast<size_t>(tag[7]) << 14) |
                                (static_cast<size_t>(tag[8]) << 7) |
                                static_cast<size_t>(tag[9]);
                            context.leading_id3_remaining = 10 + payload;
                            ESP_LOGI(kTag,
                                     "skipping leading ID3v2.%u tag: %u bytes",
                                     static_cast<unsigned>(tag[3]),
                                     static_cast<unsigned>(
                                         context.leading_id3_remaining));
                        }
                    }
                    if (context.leading_id3_remaining) {
                        const size_t skipped = std::min(
                            bytes, context.leading_id3_remaining);
                        context.leading_id3_remaining -= skipped;
                        audio_offset = skipped;
                        if (audio_offset == bytes) continue;
                    }
                    uint8_t* audio_data = decoder_input + audio_offset;
                    const size_t audio_bytes = bytes - audio_offset;
                    if (!context.decoder) {
                        context.decoder_type = chooseCodec(source_url, context.content_type,
                                                           audio_data, audio_bytes);
                        std::snprintf(context.format_name, sizeof(context.format_name), "%s",
                                      containedCodecName(context.decoder_type,
                                                         audio_data, audio_bytes));
                        // After a background reconnect the PCM queue is still
                        // playing; never pause decoding for a startup reserve.
                        if (!is_dlna && !spliced_decoder) {
                            const bool flac = std::strcmp(context.format_name, "FLAC") == 0;
                            const size_t limit = context.network_capacity - kHttpReadBytes;
                            if (flac && !context.icy_bitrate_kbps) {
                                prefill_target = std::min(flac_startup_bytes, limit);
                            }
                            const size_t startup_bytes = flac ? flac_startup_bytes : prefill_target;
                            // Include the first audio block already in decoder_input.
                            const size_t remaining = startup_bytes - std::min(startup_bytes, audio_bytes);
                            if (startup_bytes > probe_target && !reader.done.load(std::memory_order_acquire) &&
                                !waitForNetworkReserve(flac ? "FLAC startup" : "startup reserve", remaining,
                                                       esp_timer_get_time() - startup_us)) {
                                if (reader.done.load(std::memory_order_acquire)) failure.reason = reader.failure_reason;
                                end_reason = "network prefill interrupted";
                                break;
                            }
                        }
                        context.track_flac_pages = !is_dlna && !context.external_metadata &&
                            context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_OGG &&
                            std::strcmp(context.format_name, "FLAC") == 0;
                        context.track_vorbis_pages = !is_dlna &&
                            std::strcmp(context.format_name, "Vorbis") == 0 &&
                            audio_bytes >= 4 && std::memcmp(audio_data, "OggS", 4) == 0;
                        if (context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_NONE) {
                            status(app::TextId::UnsupportedStream);
                            failure.reason = app::TextId::UnsupportedStream;
                            context.failed = true;
                            end_reason = "unsupported stream format";
                            break;
                        }
                        esp_audio_simple_dec_cfg_t decoder_cfg{};
                        decoder_cfg.dec_type = context.decoder_type;
                        decoder_cfg.use_frame_dec = false;
                        if (decoder_cfg.dec_type == ESP_AUDIO_SIMPLE_DEC_TYPE_AAC) {
                            decoder_cfg.dec_cfg = &aac_config;
                            decoder_cfg.cfg_size = sizeof(aac_config);
                        }
                        const esp_audio_err_t decoder_result =
                            esp_audio_simple_dec_open(&decoder_cfg, &context.decoder);
                        if (decoder_result != ESP_AUDIO_ERR_OK) {
                            ESP_LOGE(kTag, "%s decoder open failed: %d",
                                     codecName(context.decoder_type),
                                     static_cast<int>(decoder_result));
                            failure.reason = decoder_result == ESP_AUDIO_ERR_MEM_LACK
                                ? app::TextId::RadioMemoryLow : app::TextId::DecoderInitFailed;
                            status(failure.reason);
                            context.failed = true;
                            end_reason = "decoder init failed";
                            break;
                        }
                        spliced_decoder = false;
                        ESP_LOGI(kTag, "station %u codec: %s (content-type: %s) stack_hwm=%u",
                                 static_cast<unsigned>(index + 1), context.format_name,
                                 context.content_type[0] ? context.content_type : "unspecified",
                                 static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
                    }
                    if (!consumeIcy(context, audio_data,
                                    static_cast<int>(audio_bytes))) {
                        context.failed = true;
                        end_reason = context.decode_error == app::TextId::RadioOutputFailed
                            ? "PCM output rejected samples" : "stream parsing or decoding failed";
                        failure.reason = context.decode_error;
                        break;
                    }
                    if (context.audio_bytes_without_pcm >= kDecoderProbeBytes &&
                        (!context.format_ready || (!is_dlna &&
                         esp_timer_get_time() - context.last_pcm_us >= kStreamIdleTimeoutUs))) {
                        ESP_LOGW(kTag, "%s: %u audio bytes without PCM, reopening stream",
                                 codecName(context.decoder_type),
                                 static_cast<unsigned>(context.audio_bytes_without_pcm));
                        context.failed = true;
                        end_reason = "no decodable audio frames";
                        failure.reason = app::TextId::RadioNoAudio;
                        break;
                    }
                } else if (reader.done.load(std::memory_order_acquire)) {
                    end_reason = reader.end_reason;
                    failure.reason = reader.failure_reason;
                    break;
                }
            }
            reader.cancel.store(true, std::memory_order_release);
            bool reader_stopped_in_time =
                xSemaphoreTake(reader_stopped, pdMS_TO_TICKS(kReaderStopTimeoutMs)) == pdTRUE;
            if (!reader_stopped_in_time && reader.reconnecting.load(std::memory_order_acquire)) {
                // A DNS lookup or TLS handshake cannot be interrupted; never
                // delete the task in the middle of one.
                ESP_LOGW(kTag, "waiting for background reconnect to finish before stopping");
                reader_stopped_in_time = xSemaphoreTake(
                    reader_stopped, pdMS_TO_TICKS(kReaderReconnectStopTimeoutMs)) == pdTRUE;
            }
            if (!reader_stopped_in_time) {
                ESP_LOGE(kTag, "HTTP reader did not stop within its bounded read timeout");
                context.failed = true;
                end_reason = "HTTP reader stop timeout";
                failure.reason = app::TextId::RadioDataTimeout;
            } else if (std::strcmp(end_reason, "connection ended") == 0) {
                end_reason = reader.end_reason;
            }
            ESP_LOGI(kTag, "HTTP reader stopped: %s, stack_hwm=%lu",
                     reader.end_reason,
                     static_cast<unsigned long>(reader.stack_high_water));
            vTaskDeleteWithCaps(reader_task);
            vQueueDelete(splices);
            natural_eof = is_dlna &&
                std::strcmp(reader.end_reason, "stream closed") == 0 &&
                context.format_ready && !context.failed;
            if (!enabled_.load(std::memory_order_acquire) || selected_revision != revision()) {
                end_reason = "station changed or stopped";
            }
            break;
        }
        // A live stream normally ends through a network error, not a clean EOF.
        // Playing for several seconds still counts as a valid connection.
        worked = context.format_ready && !context.failed &&
            (is_dlna ? context.frames > 0
                     : context.frames >= 5 * context.sample_rate);
        completed = natural_eof && worked && selected_revision == revision() &&
            enabled_.load(std::memory_order_acquire);
        if (completed) {
            // The HTTP file may finish while decoded PCM is still queued. Let
            // the current epoch drain before the controller starts the next
            // DLNA track so its tail is not clipped.
            const int64_t deadline = esp_timer_get_time() + 5000000LL;
            while (enabled_.load(std::memory_order_acquire) &&
                   selected_revision == revision() &&
                   output_.pcmFillPercent() > 2 &&
                   esp_timer_get_time() < deadline) {
                vTaskDelay(pdMS_TO_TICKS(20));
            }
        }
        if (selected_revision != revision() || !enabled_.load(std::memory_order_acquire)) {
            ESP_LOGI(kTag, "station %u stopped: %s, PCM frames=%lu",
                     static_cast<unsigned>(index + 1), end_reason,
                     static_cast<unsigned long>(context.frames));
        } else {
            ESP_LOGW(kTag, "station %u stream ended: %s, status=%d, PCM frames=%lu",
                     static_cast<unsigned>(index + 1), end_reason, code,
                     static_cast<unsigned long>(context.frames));
        }
        esp_http_client_cleanup(client);
    }
    if (context.decoder) esp_audio_simple_dec_close(context.decoder);
    if (context.loudness) context.loudness->~LoudnessMeter();
    heap_caps_free(loudness_storage);
    heap_caps_free(context.decoded);
    heap_caps_free(context.stereo);
    heap_caps_free(context.comment_packet);
    heap_caps_free(context.compressed);
    if (context.network_stream) vStreamBufferDelete(context.network_stream);
    heap_caps_free(network_storage);
    heap_caps_free(network_read_buffer);
    heap_caps_free(decoder_input);
    stream_bitrate_bps_.store(0, std::memory_order_release);
    network_buffered_bytes_.store(0, std::memory_order_release);
    return worked;
}

void RadioStream::runMetadata() {
    constexpr int64_t kPollUs = 15 * 1000000LL;
    constexpr int64_t kRetryUs = 5 * 1000000LL;
    constexpr int64_t kExpireUs = 60 * 1000000LL;
    // Helper stacks and the HTTP/TLS bulk allocations live in PSRAM. Keep
    // modest internal headroom for HTTP/TCP control allocations. Hardware AES
    // is intentionally disabled: its DMA path can require a contiguous
    // internal buffer as large as a TLS record, which is unreliable beside
    // the display and I2S DMA on ESP32-S3.
    // The contiguous-block guard below is the hard requirement.  With TLS
    // payloads in PSRAM, 16 KiB total internal headroom is sufficient for the
    // HTTP/TCP control objects while still allowing ESP-MQTT to coexist.
    constexpr size_t kMinimumInternalHeap = 16 * 1024;
    constexpr size_t kMinimumInternalBlock = 7 * 1024;
    uint32_t observed_revision = 0;
    int64_t next_attempt = 0;
    int64_t last_success = 0;
    int64_t last_defer_log = 0;
    bool expired = false;
    char previous_title[96] = {};

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        const int64_t now = esp_timer_get_time();
        const uint32_t selected_revision = revision();
        if (selected_revision != observed_revision) {
            observed_revision = selected_revision;
            next_attempt = now + 3 * 1000000LL;
            last_success = 0;
            expired = false;
            previous_title[0] = '\0';
        }
        if (!enabled_.load(std::memory_order_acquire)) continue;
        if (stream_mode_.load(std::memory_order_acquire) !=
            StreamMode::WebRadio) continue;
        net::Station station{};
        if (!catalog_.copyAt(selected_.load(std::memory_order_acquire), station)) continue;
        const net::ExternalMetadataSource source = net::externalMetadataSource(station);
        if (!source.id) continue;

        if (last_success && now - last_success >= kExpireUs && !expired) {
            app::UiEvent event{};
            event.kind = app::UiEventKind::MetadataChanged;
            event.generation = ui_generation_.load(std::memory_order_acquire);
            event.text_id = app::TextId::NoTrackInfo;
            if (selected_revision == revision() && enabled_.load(std::memory_order_acquire)) {
                if (app::post_ui(event)) {
                    previous_title[0] = '\0';
                    expired = true;
                    ESP_LOGW(kMetadataTag, "external META expired after 60 s without refresh");
                }
            }
        }
        if (now < next_attempt) continue;
        wifi_ap_record_t access_point{};
        const size_t free_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        const size_t largest_internal = heap_caps_get_largest_free_block(
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        const bool wifi_connected = esp_wifi_sta_get_ap_info(&access_point) == ESP_OK;
        const bool clock_ready = std::time(nullptr) >= 1609459200;
        const uint8_t pcm_percent = output_.pcmFillPercent();
        const uint32_t network_buffered =
            network_buffered_bytes_.load(std::memory_order_acquire);
        // TLS now allocates from PSRAM. Several MP3 stations settle at 33-39 KiB
        // free internally, so the old 40 KiB gate prevented every lookup.
        // Retain a separate contiguous-block guard for the HTTP client's
        // smaller internal allocations.
        if (!wifi_connected || !clock_ready || pcm_percent < 75 ||
            network_buffered < kExternalMetadataReserveBytes ||
            free_internal < kMinimumInternalHeap ||
            largest_internal < kMinimumInternalBlock) {
            if (now - last_defer_log >= 30 * 1000000LL) {
                ESP_LOGI(kMetadataTag,
                    "external META deferred: wifi=%d clock=%d pcm=%u%% net=%u/%u internal=%u/%u largest=%u/%u",
                    wifi_connected, clock_ready, pcm_percent,
                    static_cast<unsigned>(network_buffered),
                    static_cast<unsigned>(kExternalMetadataReserveBytes),
                    static_cast<unsigned>(free_internal),
                    static_cast<unsigned>(kMinimumInternalHeap),
                    static_cast<unsigned>(largest_internal),
                    static_cast<unsigned>(kMinimumInternalBlock));
                last_defer_log = now;
            }
            next_attempt = now + kRetryUs;
            continue;
        }
        char title[96] = {};
        const bool fetched = net::fetchExternalMetadata(source, title, sizeof(title));
        next_attempt = esp_timer_get_time() + (fetched ? (source.stream_url ? 20000000LL : kPollUs) : kRetryUs);
        if (selected_revision != revision() || !enabled_.load(std::memory_order_acquire)) continue;
        if (!fetched) {
            ESP_LOGW(kMetadataTag,
                     "external META lookup failed for ID=%s; audio continues (internal=%u largest=%u)",
                     source.stream_url ? "Icecast" : source.id,
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                     static_cast<unsigned>(heap_caps_get_largest_free_block(
                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
            continue;
        }
        last_success = esp_timer_get_time();
        expired = false;
        if (std::strcmp(previous_title, title) == 0) continue;
        app::UiEvent event{};
        event.kind = app::UiEventKind::MetadataChanged;
        event.generation = ui_generation_.load(std::memory_order_acquire);
        if (!title[0]) event.text_id = app::TextId::NoTrackInfo;
        std::snprintf(event.text, sizeof(event.text), "%s", title);
        if (app::post_ui(event)) {
            std::snprintf(previous_title, sizeof(previous_title), "%s", title);
            ESP_LOGI(kMetadataTag, "external META: %s", title);
        }
    }
}

void RadioStream::run() {
    bool decoder_ready = false;
    uint8_t consecutive_failures = 0;
    uint32_t failure_revision = 0;
    int64_t next_wifi_status_us = 0;
    int64_t next_flush_us = 0;
    while (true) {
        if (!enabled_.load(std::memory_order_acquire) && output_.mode() == OutputMode::Off &&
            esp_timer_get_time() >= next_flush_us) {
            loudness_profiles_.flushPending();
            next_flush_us = esp_timer_get_time() + 1000000;
        }
        if (!wifi_.connected()) {
            if (!wifi_.connect(keep_wifi_connected_)) {
                if (!enabled_.load(std::memory_order_acquire)) next_wifi_status_us = 0;
                else if (esp_timer_get_time() >= next_wifi_status_us) {
                    status(app::TextId::WifiSetupAddress);
                    next_wifi_status_us = esp_timer_get_time() + 10000000;
                }
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
        }
        next_wifi_status_us = 0;
        if (!enabled_.load(std::memory_order_acquire)) {
            consecutive_failures = 0;
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (!decoder_ready) {
            decoder_ready = ensureDecodersRegistered();
            if (!decoder_ready) {
                status(app::TextId::DecoderRegistrationFailed);
                enabled_.store(false, std::memory_order_release);
                app::Command failed{};
                failed.kind = stream_mode_.load(std::memory_order_acquire) ==
                                      StreamMode::DlnaTrack
                    ? app::CommandKind::DlnaPlaybackFailed
                    : app::CommandKind::RadioFailed;
                failed.playback_revision = revision();
                failed.radio_failure.reason = app::TextId::DecoderRegistrationFailed;
                app::post_command(failed);
                continue;
            }
        }
        if (!enabled_.load(std::memory_order_acquire)) continue;
        const uint32_t selected_revision = revision();
        if (failure_revision != selected_revision) {
            loudness_profiles_.flushPending();
            consecutive_failures = 0;
            failure_revision = selected_revision;
        }
        const size_t station_index = selected_.load(std::memory_order_acquire);
        const StreamMode mode = stream_mode_.load(std::memory_order_acquire);
        net::Station station{};
        net::dlna::PlaybackTrack dlna_track{};
        bool selection_valid = false;
        if (mode == StreamMode::DlnaTrack) {
            if (selection_mutex_ &&
                xSemaphoreTake(selection_mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
                dlna_track = *dlna_track_;
                xSemaphoreGive(selection_mutex_);
                selection_valid = dlna_track.resource_url[0] != '\0';
            }
        } else {
            selection_valid = catalog_.copyAt(station_index, station);
        }
        if (!selection_valid) {
            status(app::TextId::NoStationSelected);
            enabled_.store(false, std::memory_order_release);
            app::Command failed{};
            failed.kind = mode == StreamMode::DlnaTrack
                ? app::CommandKind::DlnaPlaybackFailed
                : app::CommandKind::RadioFailed;
            failed.playback_revision = revision();
            failed.radio_failure.reason = app::TextId::NoStationSelected;
            app::post_command(failed);
            continue;
        }
        const char* source_url = mode == StreamMode::DlnaTrack
            ? dlna_track.resource_url : station.url;
        if (std::strncmp(source_url, "https://", 8) == 0 &&
            std::time(nullptr) < 1609459200) {
            status(app::TextId::SynchronizingClock);
            for (int attempt = 0; attempt < 8 && std::time(nullptr) < 1609459200 &&
                                  selected_revision == revision() &&
                                  enabled_.load(std::memory_order_acquire); ++attempt) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
            if (selected_revision != revision() || !enabled_.load(std::memory_order_acquire)) continue;
            if (std::time(nullptr) < 1609459200) {
                status(app::TextId::HttpsNeedsClock);
                enabled_.store(false, std::memory_order_release);
                app::Command failed{};
                failed.kind = mode == StreamMode::DlnaTrack
                    ? app::CommandKind::DlnaPlaybackFailed
                    : app::CommandKind::RadioFailed;
                failed.playback_revision = revision();
                failed.radio_failure.reason = app::TextId::HttpsNeedsClock;
                app::post_command(failed);
                continue;
            }
        }
        ESP_LOGI(kTag, "opening %s %u: %s",
                 mode == StreamMode::DlnaTrack ? "DLNA track" : "station",
                 static_cast<unsigned>(station_index + 1),
                 mode == StreamMode::DlnaTrack ? dlna_track.title : station.name);
        active_.store(true, std::memory_order_release);
        bool completed = false;
        app::RadioFailure failure{};
        const bool played = playOnce(
            mode == StreamMode::WebRadio ? &station : nullptr,
            mode == StreamMode::DlnaTrack ? &dlna_track : nullptr,
            station_index, selected_revision, completed, failure);
        active_.store(false, std::memory_order_release);
        if (enabled_.load(std::memory_order_acquire)) {
            if (selected_revision != revision()) {
                consecutive_failures = 0;
                continue; // Station switch is not a stream failure.
            }
            if (mode == StreamMode::DlnaTrack) {
                enabled_.store(false, std::memory_order_release);
                app::Command result{};
                result.kind = completed
                    ? app::CommandKind::DlnaTrackEnded
                    : app::CommandKind::DlnaPlaybackFailed;
                result.playback_revision = selected_revision;
                app::post_command(result);
                consecutive_failures = 0;
                continue;
            }
            consecutive_failures = played ? 0 : consecutive_failures + 1;
            if (consecutive_failures >= 3) {
                enabled_.store(false, std::memory_order_release);
                app::Command failed{app::CommandKind::RadioFailed, selected_revision};
                failed.radio_failure = failure;
                app::post_command(failed);
                continue;
            }
            status(app::TextId::RadioInterruptedRetrying);
            vTaskDelay(pdMS_TO_TICKS(1500));
        }
    }
}

} // namespace audio

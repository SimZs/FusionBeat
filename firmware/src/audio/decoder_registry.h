#pragma once

#include "esp_audio_simple_dec.h"

namespace audio {

inline uint32_t decoderBitrateBps(esp_audio_simple_dec_type_t type, uint32_t reported) {
    // The MP3 decoder can report kb/s. Valid MP3 bit/s values exceed 1000.
    return type == ESP_AUDIO_SIMPLE_DEC_TYPE_MP3 && reported < 1000 ? reported * 1000 : reported;
}

// Registers the enabled ESP Audio Codec decoders exactly once, even when the
// web and SD producer tasks become active at nearly the same time.
bool ensureDecodersRegistered();

} // namespace audio

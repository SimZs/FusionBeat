#pragma once

#include <cstddef>
#include <cstdint>

namespace app {

inline constexpr size_t kEqualizerBandCount = 5;

enum class EqualizerPreset : uint8_t {
    Custom = 0,
    Pop,
    Blues,
    Rock,
    Metal,
    Jazz,
    Country,
    Reggae,
    Swing,
    Voice,
    // Keep Playlist at value 10: it is already persisted by released test
    // firmware and must not be reinterpreted after adding more profiles.
    Playlist,
    Soul,
    DrumAndBass,
    Techno,
    Disco,
    Count,
};

// POD by design: settings travel through the FreeRTOS command/UI queues.
struct EqualizerSettings {
    EqualizerPreset preset = EqualizerPreset::Custom;
    int8_t bands_db[kEqualizerBandCount]{};
    // Kept independently from the active curve. Fixed and playlist-driven
    // profiles may replace bands_db, but selecting Custom must restore the
    // user's own curve instead of inheriting the last preset.
    int8_t custom_bands_db[kEqualizerBandCount]{};
};

struct EqualizerPresetDefinition {
    EqualizerPreset preset;
    int8_t bands_db[kEqualizerBandCount];
};

// The first six curves retain FusionEdge's bass/middle/treble values by
// mapping bass to 60/250 Hz and treble to 4/12 kHz.  The remaining three are
// native five-band FusionBeat curves.  Custom is intentionally not a Flat
// preset; it simply preserves the user's slider values.
inline constexpr EqualizerPresetDefinition kEqualizerPresets[] = {
    {EqualizerPreset::Custom,  { 0,  0,  0,  0,  0}},
    {EqualizerPreset::Pop,     {-1, -1,  5,  5,  5}},
    {EqualizerPreset::Blues,   { 4,  4,  6,  0,  0}},
    {EqualizerPreset::Rock,    { 3,  3,  0,  5,  5}},
    {EqualizerPreset::Metal,   { 6,  6, -3,  5,  5}},
    {EqualizerPreset::Jazz,    {-2, -2,  0,  3,  3}},
    {EqualizerPreset::Country, { 1,  1,  2,  4,  4}},
    {EqualizerPreset::Reggae,  { 3,  1, -2,  2,  1}},
    {EqualizerPreset::Swing,   { 2,  1,  0,  2,  3}},
    {EqualizerPreset::Voice,   {-6, -3,  5,  4, -2}},
    {EqualizerPreset::Soul,    { 2,  3,  2,  1,  2}},
    {EqualizerPreset::DrumAndBass, { 6,  4, -2,  2,  4}},
    {EqualizerPreset::Techno,  { 5,  2, -2,  4,  5}},
    {EqualizerPreset::Disco,   { 5,  3, -2,  3,  5}},
};

inline constexpr const EqualizerPresetDefinition* equalizerPreset(
    EqualizerPreset preset) {
    for (const EqualizerPresetDefinition& definition : kEqualizerPresets) {
        if (definition.preset == preset) return &definition;
    }
    return nullptr;
}

inline bool equalizerGenreEquals(const char* left, const char* right) {
    if (!left || !right) return false;
    while (*left && *right) {
        char a = *left++;
        char b = *right++;
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return *left == '\0' && *right == '\0';
}

// Playlist files use stable English values regardless of the display
// language. Empty means a neutral five-band curve; Custom recalls the user's
// separately stored curve.
inline bool equalizerPresetForGenre(const char* genre,
                                    EqualizerPreset& preset) {
    struct GenrePreset { const char* genre; EqualizerPreset preset; };
    static constexpr GenrePreset genres[] = {
        {"Custom", EqualizerPreset::Custom},
        {"Pop", EqualizerPreset::Pop},
        {"Blues", EqualizerPreset::Blues},
        {"Rock", EqualizerPreset::Rock},
        {"Metal", EqualizerPreset::Metal},
        {"Jazz", EqualizerPreset::Jazz},
        {"Country", EqualizerPreset::Country},
        {"Reggae", EqualizerPreset::Reggae},
        {"Swing", EqualizerPreset::Swing},
        {"Voice", EqualizerPreset::Voice},
        {"Soul", EqualizerPreset::Soul},
        {"DrumAndBass", EqualizerPreset::DrumAndBass},
        {"Techno", EqualizerPreset::Techno},
        {"Disco", EqualizerPreset::Disco},
    };
    if (!genre || !*genre) return false;
    for (const GenrePreset& candidate : genres) {
        if (equalizerGenreEquals(genre, candidate.genre)) {
            preset = candidate.preset;
            return true;
        }
    }
    return false;
}

inline bool validEqualizerGenre(const char* genre) {
    if (!genre || !*genre) return true;
    EqualizerPreset preset{};
    return equalizerPresetForGenre(genre, preset);
}

inline void setEqualizerPresetBands(EqualizerSettings& settings,
                                    EqualizerPreset preset) {
    if (preset == EqualizerPreset::Custom) {
        for (size_t band = 0; band < kEqualizerBandCount; ++band)
            settings.bands_db[band] = settings.custom_bands_db[band];
        return;
    }
    const EqualizerPresetDefinition* definition = equalizerPreset(preset);
    if (!definition) return;
    for (size_t band = 0; band < kEqualizerBandCount; ++band)
        settings.bands_db[band] = definition->bands_db[band];
}

inline EqualizerSettings resolvePlaylistEqualizer(
    const EqualizerSettings& configured, const char* genre) {
    EqualizerSettings resolved = configured;
    resolved.preset = EqualizerPreset::Playlist;
    EqualizerPreset genre_preset{};
    if (!equalizerPresetForGenre(genre, genre_preset)) {
        for (int8_t& gain : resolved.bands_db) gain = 0;
    } else {
        setEqualizerPresetBands(resolved, genre_preset);
    }
    return resolved;
}

inline constexpr bool validEqualizerSettings(
    const EqualizerSettings& settings) {
    if (settings.preset >= EqualizerPreset::Count) return false;
    for (const int8_t gain : settings.bands_db) {
        if (gain < -12 || gain > 12) return false;
    }
    for (const int8_t gain : settings.custom_bands_db) {
        if (gain < -12 || gain > 12) return false;
    }
    return true;
}

} // namespace app

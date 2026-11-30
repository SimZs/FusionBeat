#pragma once

#include <cstddef>
#include <cstdint>

namespace app {

// Stable semantic IDs for physical remote controls.  The first twenty entries
// preserve the FusionEdge order; new functionality is appended so stored
// mappings never change meaning when the registry grows.
enum class RemoteAction : uint8_t {
    Power = 0,
    PlayPause,
    Back,
    Previous,
    Playlist,
    Next,
    VolumeDown,
    Source,
    VolumeUp,
    Digit1,
    Digit2,
    Digit3,
    Digit4,
    Digit5,
    Digit6,
    Digit7,
    Digit8,
    Digit9,
    Digit0,
    Settings,
    Mute,
    Favorites,
    FavoriteToggle,
    Equalizer,
    Output,
    Shuffle,
    Repeat,
    Weather,
    Up,
    Down,
    Left,
    Right,
    Ok,
    Home,
    Count,
};

inline constexpr size_t kRemoteActionCount =
    static_cast<size_t>(RemoteAction::Count);
inline constexpr size_t kRemoteCodeSlots = 3;

} // namespace app

#pragma once

#include "app/localization.h"
#include "app/model.h"
#include "app/namedays.h"

namespace net {
class SavedWifi;
class DlnaService;
struct DeviceSettingsSnapshot;
}
namespace media {
class FavoriteIndex;
class PlaylistNameIndex;
class StationArtworkService;
}

namespace ui {
bool start(net::SavedWifi& wifi, const app::LocalizationRegistry& languages,
           const app::NamedayRegistry& namedays,
           const net::DeviceSettingsSnapshot& settings,
           const media::PlaylistNameIndex& web_playlist,
           const media::PlaylistNameIndex* sd_playlist,
           const media::FavoriteIndex& favorites,
           media::StationArtworkService& artwork,
           net::DlnaService& dlna);
}


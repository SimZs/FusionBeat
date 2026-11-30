"""MQTT-backed FusionBeat media player."""

from time import monotonic
from typing import Any

import aiohttp

from homeassistant.components import mqtt
from homeassistant.components.media_player import (
    BrowseError,
    BrowseMedia,
    MediaClass,
    MediaPlayerEntity,
    MediaPlayerEntityFeature,
    MediaPlayerState,
    MediaType,
)
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import HomeAssistant, callback
from homeassistant.exceptions import HomeAssistantError
from homeassistant.helpers.aiohttp_client import async_get_clientsession
from homeassistant.helpers.device_registry import DeviceInfo
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from .const import (
    CONF_DEVICE_ID,
    CONF_ROOT_TOPIC,
    CONF_SOFTWARE_VERSION,
    CONF_WEB_URL,
    DOMAIN,
)
from .protocol import (
    COMMAND_TO_SOURCE,
    MAX_PLAYLIST_BYTES,
    MAX_PLAYLIST_ITEMS,
    SOURCE_TO_COMMAND,
    SOURCES,
    parse_json_object,
    valid_web_url,
)

PLAYLIST_CACHE_SECONDS = 30


async def async_setup_entry(
    hass: HomeAssistant, entry: ConfigEntry, async_add_entities: AddEntitiesCallback
) -> None:
    async_add_entities([FusionBeatMediaPlayer(entry)])


class FusionBeatMediaPlayer(MediaPlayerEntity):
    _attr_should_poll = False
    _attr_has_entity_name = True
    _attr_name = None
    _attr_icon = "mdi:radio"
    _attr_volume_step = 0.01
    _attr_supported_features = (
        MediaPlayerEntityFeature.PLAY
        | MediaPlayerEntityFeature.PAUSE
        | MediaPlayerEntityFeature.STOP
        | MediaPlayerEntityFeature.NEXT_TRACK
        | MediaPlayerEntityFeature.PREVIOUS_TRACK
        | MediaPlayerEntityFeature.VOLUME_SET
        | MediaPlayerEntityFeature.VOLUME_MUTE
        | MediaPlayerEntityFeature.PLAY_MEDIA
        | MediaPlayerEntityFeature.TURN_ON
        | MediaPlayerEntityFeature.TURN_OFF
        | MediaPlayerEntityFeature.SELECT_SOURCE
        | MediaPlayerEntityFeature.BROWSE_MEDIA
    )

    def __init__(self, entry: ConfigEntry) -> None:
        self._root = entry.data[CONF_ROOT_TOPIC]
        self._device_id = entry.data[CONF_DEVICE_ID]
        self._web_url = entry.data.get(CONF_WEB_URL, "")
        self._attr_unique_id = f"{self._device_id}_player"
        self._attr_device_info = DeviceInfo(
            identifiers={(DOMAIN, self._device_id)},
            name=entry.title,
            manufacturer="FusionBeat",
            model="ESP32-S3 Media Player",
            sw_version=entry.data.get(CONF_SOFTWARE_VERSION) or None,
        )
        self._online = False
        self._radio_state: dict[str, Any] = {}
        self._playlist_cache: list[dict[str, Any]] | None = None
        self._playlist_at = 0.0
        self._playlist_source = ""

    async def async_added_to_hass(self) -> None:
        await super().async_added_to_hass()

        @callback
        def availability(message: Any) -> None:
            self._online = message.payload == "online"
            self.async_write_ha_state()

        @callback
        def state(message: Any) -> None:
            value = parse_json_object(message.payload)
            if value is not None:
                if value.get("source") != self._radio_state.get("source"):
                    self._playlist_cache = None
                self._radio_state = value
                self.async_write_ha_state()

        for suffix, handler in (("availability", availability), ("state", state)):
            unsubscribe = await mqtt.async_subscribe(self.hass, f"{self._root}{suffix}", handler)
            self.async_on_remove(unsubscribe)

    @property
    def available(self) -> bool:
        return self._online

    @property
    def state(self) -> MediaPlayerState | None:
        if not self._online:
            return None
        if self._radio_state.get("standby") is True:
            return MediaPlayerState.OFF
        playback = self._radio_state.get("playback")
        if playback == "playing":
            return MediaPlayerState.PLAYING
        if playback == "paused":
            return MediaPlayerState.PAUSED
        return MediaPlayerState.IDLE

    @property
    def volume_level(self) -> float | None:
        value = self._radio_state.get("volume")
        return value / 100 if type(value) is int and 0 <= value <= 100 else None

    @property
    def is_volume_muted(self) -> bool | None:
        value = self._radio_state.get("muted")
        return value if isinstance(value, bool) else None

    @property
    def media_title(self) -> str | None:
        title = self._radio_state.get("title")
        artist = self._radio_state.get("artist")
        if isinstance(title, str) and title:
            return f"{artist} — {title}" if isinstance(artist, str) and artist else title
        return None

    @property
    def media_channel(self) -> str | None:
        value = self._radio_state.get("stationName")
        return value if isinstance(value, str) and value else None

    @property
    def media_content_id(self) -> str | None:
        value = self._radio_state.get("station")
        return str(value) if type(value) is int and value > 0 else None

    @property
    def media_content_type(self) -> MediaType:
        return MediaType.MUSIC

    @property
    def media_position(self) -> float | None:
        value = self._radio_state.get("positionMs")
        return value / 1000 if type(value) is int and value >= 0 else None

    @property
    def media_duration(self) -> float | None:
        value = self._radio_state.get("durationMs")
        return value / 1000 if type(value) is int and value > 0 else None

    @property
    def source(self) -> str | None:
        return COMMAND_TO_SOURCE.get(self._radio_state.get("source"))

    @property
    def source_list(self) -> list[str]:
        return list(SOURCES)

    @property
    def extra_state_attributes(self) -> dict[str, Any]:
        return {
            "root_topic": self._root,
            "station_number": self._radio_state.get("station", 0),
            "station_total": self._radio_state.get("stationTotal", 0),
            "artist": self._radio_state.get("artist", ""),
            "shuffle": self._radio_state.get("shuffle", False),
            "repeat": self._radio_state.get("repeat", 0),
            "favorite": self._radio_state.get("favorite", False),
            "wifi": self._radio_state.get("wifi", {}),
            "bluetooth": self._radio_state.get("bluetooth", {}),
            "alarm": self._radio_state.get("alarm", {}),
        }

    async def _send(self, command: str) -> None:
        await mqtt.async_publish(
            self.hass, f"{self._root}command", command, qos=0, retain=False
        )

    async def async_media_play(self) -> None:
        await self._send("playback=play")

    async def async_media_pause(self) -> None:
        await self._send("playback=pause")

    async def async_media_stop(self) -> None:
        await self._send("playback=stop")

    async def async_media_next_track(self) -> None:
        await self._send("next")

    async def async_media_previous_track(self) -> None:
        await self._send("previous")

    async def async_set_volume_level(self, volume: float) -> None:
        if not isinstance(volume, (float, int)) or not 0 <= volume <= 1:
            raise HomeAssistantError("Volume must be between 0 and 1")
        await self._send(f"volume={round(volume * 100)}")

    async def async_mute_volume(self, mute: bool) -> None:
        if self.is_volume_muted is not mute:
            await self._send("mute=toggle")

    async def async_turn_on(self) -> None:
        await self._send("power=on")

    async def async_turn_off(self) -> None:
        await self._send("power=off")

    async def async_select_source(self, source: str) -> None:
        value = SOURCE_TO_COMMAND.get(source)
        if value is None:
            raise HomeAssistantError(f"Unknown FusionBeat source: {source}")
        await self._send(f"source={value}")

    async def _load_playlist(self) -> list[dict[str, Any]]:
        source = str(self._radio_state.get("source", ""))
        if (
            self._playlist_cache is not None
            and self._playlist_source == source
            and monotonic() - self._playlist_at < PLAYLIST_CACHE_SECONDS
        ):
            return self._playlist_cache
        if not valid_web_url(self._web_url):
            raise BrowseError("FusionBeat WebUI address is not available")
        url = f"{self._web_url.rstrip('/')}/api/player/list?page=1&limit={MAX_PLAYLIST_ITEMS}"
        session = async_get_clientsession(self.hass)
        timeout = aiohttp.ClientTimeout(total=8, connect=3)
        try:
            async with session.get(url, timeout=timeout, allow_redirects=False) as response:
                if response.status != 200:
                    raise BrowseError(f"Playlist returned HTTP {response.status}")
                if int(response.headers.get("Content-Length", "0") or 0) > MAX_PLAYLIST_BYTES:
                    raise BrowseError("Playlist response is too large")
                data = await response.json(content_type=None)
        except (aiohttp.ClientError, TimeoutError, ValueError) as err:
            raise BrowseError("Cannot fetch the playlist from FusionBeat") from err
        items = data.get("items") if isinstance(data, dict) else None
        if not isinstance(items, list):
            raise BrowseError("Invalid playlist response")
        self._playlist_cache = [item for item in items[:MAX_PLAYLIST_ITEMS] if isinstance(item, dict)]
        self._playlist_source = source
        self._playlist_at = monotonic()
        return self._playlist_cache

    async def async_browse_media(
        self, media_content_type: MediaType | str | None = None,
        media_content_id: str | None = None,
    ) -> BrowseMedia:
        items = await self._load_playlist()
        return BrowseMedia(
            title=f"{self.source or 'FusionBeat'} playlist",
            media_class=MediaClass.DIRECTORY,
            media_content_id="fusionbeat_playlist",
            media_content_type=MediaType.CHANNELS,
            can_play=False,
            can_expand=True,
            children_media_class=MediaClass.CHANNEL,
            children=[
                BrowseMedia(
                    title=(f"{item.get('artist')} — " if item.get("artist") else "")
                    + str(item.get("name") or f"Item {item.get('number') or '?'}"),
                    media_class=MediaClass.CHANNEL,
                    media_content_id=str(item.get("number", "")),
                    media_content_type=MediaType.CHANNEL,
                    can_play=True,
                    can_expand=False,
                )
                for item in items
                if type(item.get("number")) is int
            ],
        )

    async def async_play_media(self, media_type: str, media_id: str, **kwargs: Any) -> None:
        if isinstance(media_id, str) and media_id.isascii() and media_id.isdigit():
            number = int(media_id)
            if 1 <= number <= 65535:
                await self._send(f"station={number}")
                return
        raise HomeAssistantError("Use an item from the current FusionBeat playlist")


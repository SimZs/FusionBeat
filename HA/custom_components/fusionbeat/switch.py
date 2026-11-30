"""FusionBeat Clock TTS, LED screensaver and alarm switches."""

from typing import Any

from homeassistant.components.switch import SwitchEntity
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from .control_entity import FusionBeatControlMixin


async def async_setup_entry(
    hass: HomeAssistant, entry: ConfigEntry, async_add_entities: AddEntitiesCallback
) -> None:
    async_add_entities(
        [FusionBeatClockTts(entry), FusionBeatLedScreensaver(entry)]
        + [FusionBeatAlarm(entry, index) for index in range(4)]
    )


class FusionBeatClockTts(FusionBeatControlMixin, SwitchEntity):
    _attr_name = "Clock announcement"
    _attr_icon = "mdi:clock-voice"

    def __init__(self, entry: ConfigEntry) -> None:
        super().__init__(entry, "clock_tts")

    @property
    def is_on(self) -> bool | None:
        value = self._radio_state.get("clockTts", {})
        enabled = value.get("enabled") if isinstance(value, dict) else None
        return enabled if isinstance(enabled, bool) else None

    async def async_turn_on(self, **kwargs: Any) -> None:
        await self._send_command("tts=1")

    async def async_turn_off(self, **kwargs: Any) -> None:
        await self._send_command("tts=0")


class FusionBeatLedScreensaver(FusionBeatControlMixin, SwitchEntity):
    _attr_name = "LED screensaver animation"
    _attr_icon = "mdi:monitor-shimmer"

    def __init__(self, entry: ConfigEntry) -> None:
        super().__init__(entry, "led_screensaver")

    @property
    def is_on(self) -> bool | None:
        value = self._radio_state.get("led", {})
        enabled = value.get("screensaver") if isinstance(value, dict) else None
        return enabled if isinstance(enabled, bool) else None

    async def async_turn_on(self, **kwargs: Any) -> None:
        await self._send_command("led_screensaver=1")

    async def async_turn_off(self, **kwargs: Any) -> None:
        await self._send_command("led_screensaver=0")


class FusionBeatAlarm(FusionBeatControlMixin, SwitchEntity):
    _attr_icon = "mdi:alarm"

    def __init__(self, entry: ConfigEntry, index: int) -> None:
        super().__init__(entry, f"alarm_{index + 1}")
        self._index = index
        self._attr_name = f"Alarm {index + 1}"

    def _config(self) -> dict[str, Any] | None:
        alarms = self._alarm_state.get("alarms")
        if not isinstance(alarms, list):
            return None
        return next(
            (item for item in alarms if isinstance(item, dict) and item.get("index") == self._index),
            None,
        )

    @property
    def is_on(self) -> bool | None:
        config = self._config()
        return bool(config.get("enabled")) if config is not None else None

    @property
    def extra_state_attributes(self) -> dict[str, Any]:
        return self._config() or {}

    async def _set_enabled(self, enabled: bool) -> None:
        config = self._config()
        if config is None:
            return
        values = (
            self._index,
            int(enabled),
            int(config.get("hour", 7)),
            int(config.get("minute", 0)),
            int(config.get("days", 127)),
            int(config.get("mediaMode", 0)),
            int(config.get("station", 65535)),
            int(config.get("volume", 35)),
            int(config.get("fadeSeconds", 60)),
            int(config.get("snoozeMinutes", 10)),
            int(config.get("durationMinutes", 60)),
        )
        await self._send_command("alarm=" + ",".join(str(value) for value in values))

    async def async_turn_on(self, **kwargs: Any) -> None:
        await self._set_enabled(True)

    async def async_turn_off(self, **kwargs: Any) -> None:
        await self._set_enabled(False)


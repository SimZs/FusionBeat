"""FusionBeat LED strip light with brightness and effects."""

from typing import Any

from homeassistant.components.light import (
    ATTR_BRIGHTNESS,
    ATTR_EFFECT,
    ColorMode,
    LightEntity,
    LightEntityFeature,
)
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import HomeAssistant
from homeassistant.exceptions import HomeAssistantError
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from .control_entity import FusionBeatControlMixin
from .protocol import LED_EFFECTS


async def async_setup_entry(
    hass: HomeAssistant, entry: ConfigEntry, async_add_entities: AddEntitiesCallback
) -> None:
    async_add_entities([FusionBeatLedStrip(entry)])


class FusionBeatLedStrip(FusionBeatControlMixin, LightEntity):
    _attr_name = "LED strip"
    _attr_icon = "mdi:led-strip-variant"
    _attr_supported_color_modes = {ColorMode.BRIGHTNESS}
    _attr_color_mode = ColorMode.BRIGHTNESS
    _attr_supported_features = LightEntityFeature.EFFECT
    _attr_effect_list = list(LED_EFFECTS)

    def __init__(self, entry: ConfigEntry) -> None:
        super().__init__(entry, "led_strip")

    def _led(self) -> dict[str, Any]:
        value = self._radio_state.get("led", {})
        return value if isinstance(value, dict) else {}

    @property
    def is_on(self) -> bool | None:
        value = self._led().get("enabled")
        return value if isinstance(value, bool) else None

    @property
    def brightness(self) -> int | None:
        value = self._led().get("brightness")
        return round(value * 255 / 100) if type(value) is int and 0 <= value <= 100 else None

    @property
    def effect(self) -> str | None:
        value = self._led().get("effect")
        return LED_EFFECTS[value] if type(value) is int and 0 <= value < len(LED_EFFECTS) else None

    async def async_turn_on(self, **kwargs: Any) -> None:
        effect = kwargs.get(ATTR_EFFECT)
        if effect is not None:
            if effect not in LED_EFFECTS:
                raise HomeAssistantError("Unknown FusionBeat LED effect")
            await self._send_command(f"led_effect={LED_EFFECTS.index(effect)}")
        brightness = kwargs.get(ATTR_BRIGHTNESS)
        if brightness is not None:
            await self._send_command(f"led_brightness={round(brightness * 100 / 255)}")
        if self.is_on is not True:
            await self._send_command("led_enabled=1")

    async def async_turn_off(self, **kwargs: Any) -> None:
        await self._send_command("led_enabled=0")


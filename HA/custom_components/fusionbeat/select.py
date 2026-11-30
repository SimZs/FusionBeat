"""FusionBeat output and Clock TTS interval selectors."""

from homeassistant.components.select import SelectEntity
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import HomeAssistant
from homeassistant.exceptions import HomeAssistantError
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from .control_entity import FusionBeatControlMixin
from .protocol import COMMAND_TO_OUTPUT, LED_EFFECTS, OUTPUT_TO_COMMAND, OUTPUTS, TTS_INTERVALS


async def async_setup_entry(
    hass: HomeAssistant, entry: ConfigEntry, async_add_entities: AddEntitiesCallback
) -> None:
    async_add_entities([FusionBeatOutput(entry), FusionBeatTtsInterval(entry)])


class FusionBeatOutput(FusionBeatControlMixin, SelectEntity):
    _attr_name = "Audio output"
    _attr_icon = "mdi:audio-input-stereo-minijack"
    _attr_options = list(OUTPUTS)

    def __init__(self, entry: ConfigEntry) -> None:
        super().__init__(entry, "audio_output")

    @property
    def current_option(self) -> str | None:
        return COMMAND_TO_OUTPUT.get(self._radio_state.get("output"))

    async def async_select_option(self, option: str) -> None:
        value = OUTPUT_TO_COMMAND.get(option)
        if value is None:
            raise HomeAssistantError("Unknown FusionBeat output")
        await self._send_command(f"output={value}")


class FusionBeatTtsInterval(FusionBeatControlMixin, SelectEntity):
    _attr_name = "Clock announcement interval"
    _attr_icon = "mdi:clock-voice"
    _attr_options = list(TTS_INTERVALS)

    def __init__(self, entry: ConfigEntry) -> None:
        super().__init__(entry, "clock_tts_interval")

    @property
    def current_option(self) -> str | None:
        clock = self._radio_state.get("clockTts", {})
        value = clock.get("interval") if isinstance(clock, dict) else None
        option = f"{value} minutes"
        return option if option in TTS_INTERVALS else None

    async def async_select_option(self, option: str) -> None:
        if option not in TTS_INTERVALS:
            raise HomeAssistantError("Unknown Clock TTS interval")
        await self._send_command(f"tts_interval={option.split()[0]}")


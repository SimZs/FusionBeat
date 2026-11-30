"""FusionBeat alarm action buttons."""

from homeassistant.components.button import ButtonEntity
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from .control_entity import FusionBeatControlMixin


async def async_setup_entry(
    hass: HomeAssistant, entry: ConfigEntry, async_add_entities: AddEntitiesCallback
) -> None:
    async_add_entities(
        [FusionBeatAlarmAction(entry, "snooze"), FusionBeatAlarmAction(entry, "dismiss")]
        + [FusionBeatAlarmTrigger(entry, index) for index in range(4)]
    )


class FusionBeatAlarmAction(FusionBeatControlMixin, ButtonEntity):
    def __init__(self, entry: ConfigEntry, action: str) -> None:
        super().__init__(entry, f"alarm_{action}")
        self._action = action
        self._attr_name = f"Alarm {action}"
        self._attr_icon = "mdi:alarm-snooze" if action == "snooze" else "mdi:alarm-off"

    @property
    def available(self) -> bool:
        alarm = self._radio_state.get("alarm", {})
        return self._online and isinstance(alarm, dict) and bool(alarm.get("active"))

    async def async_press(self) -> None:
        await self._send_command(f"alarm_{self._action}")


class FusionBeatAlarmTrigger(FusionBeatControlMixin, ButtonEntity):
    _attr_icon = "mdi:alarm-check"

    def __init__(self, entry: ConfigEntry, index: int) -> None:
        super().__init__(entry, f"alarm_{index + 1}_trigger")
        self._index = index
        self._attr_name = f"Test alarm {index + 1}"

    async def async_press(self) -> None:
        await self._send_command(f"alarm_trigger={self._index}")


"""FusionBeat integration setup and bundled sidebar panel."""

import asyncio
import logging
from pathlib import Path

from homeassistant.components import frontend, mqtt
from homeassistant.components.http import StaticPathConfig
from homeassistant.config_entries import ConfigEntry
from homeassistant.const import Platform
from homeassistant.core import HomeAssistant
from homeassistant.exceptions import ConfigEntryNotReady

from .const import DOMAIN

PLATFORMS = [
    Platform.MEDIA_PLAYER,
    Platform.SELECT,
    Platform.SWITCH,
    Platform.LIGHT,
    Platform.BUTTON,
]
PANEL_PATH = "fusionbeat"
PANEL_URL = "/api/fusionbeat/panel.js"
PANEL_VERSION = "1.0.0"
_LOGGER = logging.getLogger(__name__)


async def _async_setup_panel(hass: HomeAssistant, entry_id: str) -> None:
    state = hass.data.setdefault(
        DOMAIN,
        {"lock": asyncio.Lock(), "entries": set(), "static_ready": False, "panel_owned": False},
    )
    async with state["lock"]:
        if not state["static_ready"]:
            await hass.http.async_register_static_paths(
                [StaticPathConfig(PANEL_URL, str(Path(__file__).parent / "frontend" / "panel.js"), False)]
            )
            state["static_ready"] = True
        if not state["entries"]:
            if frontend.async_panel_exists(hass, PANEL_PATH):
                _LOGGER.warning("FusionBeat sidebar path is already in use")
            else:
                frontend.async_register_built_in_panel(
                    hass,
                    component_name="custom",
                    sidebar_title="FusionBeat",
                    sidebar_icon="mdi:radio",
                    frontend_url_path=PANEL_PATH,
                    config={
                        "_panel_custom": {
                            "name": "fusionbeat-panel",
                            "embed_iframe": False,
                            "trust_external": False,
                            "module_url": f"{PANEL_URL}?v={PANEL_VERSION}",
                        }
                    },
                )
                state["panel_owned"] = True
        state["entries"].add(entry_id)


async def _async_update_listener(hass: HomeAssistant, entry: ConfigEntry) -> None:
    await hass.config_entries.async_reload(entry.entry_id)


async def async_setup_entry(hass: HomeAssistant, entry: ConfigEntry) -> bool:
    if not await mqtt.async_wait_for_mqtt_client(hass):
        raise ConfigEntryNotReady("MQTT client is not available")
    await hass.config_entries.async_forward_entry_setups(entry, PLATFORMS)
    try:
        await _async_setup_panel(hass, entry.entry_id)
    except (OSError, RuntimeError, ValueError):
        _LOGGER.exception("Could not set up the FusionBeat sidebar panel")
    entry.async_on_unload(entry.add_update_listener(_async_update_listener))
    return True


async def async_unload_entry(hass: HomeAssistant, entry: ConfigEntry) -> bool:
    if not await hass.config_entries.async_unload_platforms(entry, PLATFORMS):
        return False
    state = hass.data.get(DOMAIN)
    if state is not None:
        async with state["lock"]:
            state["entries"].discard(entry.entry_id)
            if not state["entries"] and state["panel_owned"]:
                frontend.async_remove_panel(hass, PANEL_PATH)
                state["panel_owned"] = False
    return True


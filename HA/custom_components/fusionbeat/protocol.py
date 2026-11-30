"""Validation and mappings for FusionBeat's MQTT protocol."""

import json
from ipaddress import IPv4Address, IPv4Network
import re
from typing import Any
from urllib.parse import urlsplit

DISCOVERY_PREFIX = "fusionbeat/discovery/"
MAX_PLAYLIST_ITEMS = 512
MAX_PLAYLIST_BYTES = 256 * 1024
_DEVICE_ID = re.compile(r"[0-9a-fA-F]{12}\Z")
_LOCAL_NETWORKS = (
    IPv4Network("10.0.0.0/8"),
    IPv4Network("172.16.0.0/12"),
    IPv4Network("192.168.0.0/16"),
)

SOURCE_TO_COMMAND = {
    "NET radio": "web",
    "SD": "sd",
    "DLNA": "dlna",
    "Bluetooth input": "bluetooth",
}
COMMAND_TO_SOURCE = {value: key for key, value in SOURCE_TO_COMMAND.items()}
SOURCES = tuple(SOURCE_TO_COMMAND)

OUTPUT_TO_COMMAND = {
    "DAC + Bluetooth": "both",
    "DAC only": "dac",
    "Bluetooth only": "bluetooth",
}
COMMAND_TO_OUTPUT = {value: key for key, value in OUTPUT_TO_COMMAND.items()}
OUTPUTS = tuple(OUTPUT_TO_COMMAND)
LED_EFFECTS = ("Standard Stereo", "Rainbow Flow", "Twinkle", "Streamline")
TTS_INTERVALS = ("15 minutes", "30 minutes", "60 minutes")


def parse_json_object(payload: str) -> dict[str, Any] | None:
    try:
        value = json.loads(payload)
    except (TypeError, ValueError):
        return None
    return value if isinstance(value, dict) else None


def parse_discovery(topic: str, payload: str) -> dict[str, str] | None:
    if not topic.startswith(DISCOVERY_PREFIX) or not topic.endswith("/config"):
        return None
    topic_id = topic[len(DISCOVERY_PREFIX) : -len("/config")]
    if not _DEVICE_ID.fullmatch(topic_id) or topic_id.lower() == "000000000000":
        return None
    data = parse_json_object(payload)
    if data is None or str(data.get("id", "")).lower() != topic_id.lower():
        return None
    root = data.get("root_topic")
    if (
        not isinstance(root, str)
        or not root.endswith("/")
        or len(root) > 95
        or any(char in root for char in ("+", "#", "\0"))
        or any(ord(char) < 0x20 for char in root)
    ):
        return None
    web_url = data.get("web_url", "")
    if not isinstance(web_url, str) or len(web_url) > 160:
        web_url = ""
    name = data.get("name")
    version = data.get("sw_version")
    return {
        "device_id": topic_id.lower(),
        "root_topic": root,
        "name": name[:80] if isinstance(name, str) and name else f"FusionBeat-{topic_id[-4:]}",
        "sw_version": version[:40] if isinstance(version, str) else "",
        "web_url": web_url,
    }


def valid_web_url(value: object) -> bool:
    if not isinstance(value, str) or len(value) > 160:
        return False
    try:
        parts = urlsplit(value)
        address = IPv4Address(parts.hostname or "")
    except ValueError:
        return False
    return (
        parts.scheme == "http"
        and any(address in network for network in _LOCAL_NETWORKS)
        and parts.port in (None, 80)
        and not parts.username
        and not parts.password
        and not parts.query
        and not parts.fragment
    )


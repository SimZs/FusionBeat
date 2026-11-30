# FusionBeat Home Assistant integration

This package adds FusionBeat as a local-push Home Assistant device through MQTT. It creates a dedicated **FusionBeat** sidebar with the player, current playlist, source and output routing, Clock TTS, LED-strip controls, and all four alarm profiles.

## Install

1. Copy `custom_components/fusionbeat` into Home Assistant's `/config/custom_components/` directory.
2. Restart Home Assistant.
3. In the FusionBeat WebUI open **Settings → Home Assistant / MQTT** and enter the same MQTT broker used by Home Assistant.
4. Enable both MQTT and Home Assistant autodiscovery.
5. Home Assistant shows a discovered FusionBeat integration. Confirm it once.

The English firmware language is permanent and the imported user language does not affect MQTT topic names. The sidebar itself follows Home Assistant's Hungarian/English UI language.

## Exposed controls

- media player: standby, play/pause, previous/next, volume, mute, source and current playlist;
- audio output: DAC + Bluetooth, DAC only, or Bluetooth only;
- Clock TTS: enable/disable and 15/30/60-minute interval;
- LED strip: power, brightness, effect and screensaver animation;
- alarm clock: four persistent profiles, enable switches, full editor, test, snooze and dismiss actions.

The integration uses the retained `state`, `alarms`, and `availability` MQTT topics. Commands are deliberately never retained, so a broker reconnect cannot replay an old control action.

## MQTT topic layout

With the default root topic:

```text
fusionbeat/<device-id>/availability
fusionbeat/<device-id>/state
fusionbeat/<device-id>/alarms
fusionbeat/<device-id>/command
fusionbeat/discovery/<device-id>/config
```

Credentials are configured only in the FusionBeat WebUI. The password is not returned by its settings API.

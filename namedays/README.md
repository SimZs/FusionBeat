# FusionBeat name-day calendars

English · [Magyar](README.hu.md)

The six JSON files in this folder are ready to upload. To make a calendar of your own, copy an existing file such as the [Hungarian calendar](fusionbeat_namedays_hu.json), rename the copy and edit it in a UTF-8 text editor.

| Field | What to enter |
| --- | --- |
| `schema` | Keep the number `1`. |
| `code` | A short, stable locale code, such as `hu`. |
| `name` | The calendar name to display on the radio. |
| `days` | Exactly 366 strings in date order, from January 1 to December 31. |

Keep February 29 as the **60th entry**, between February 28 and March 1, every year. If a day has several names, separate them with commas inside one string, for example `"Alpár,Fruzsina,Bazil"`. For a day with no names, use `""` to keep the following dates in place. Save the file as UTF-8 JSON, up to 32 KiB.

In the radio’s WebUI, open **Settings**, find the name-day calendar under additional features, and select the calendar import button. Choose your JSON file and enable the name-day display if desired. A successful upload replaces the active calendar immediately. The radio stores one calendar at a time.

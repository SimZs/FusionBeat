# FusionBeat name-day calendars

The five JSON files in this directory are ready to upload from the FusionBeat
WebUI. A successful upload atomically replaces the radio's single current
calendar and takes effect without a restart.

Package requirements:

- `schema` must be `1`;
- `code` is a stable short locale code;
- `name` is the display name shown by FusionBeat;
- `days` contains exactly 366 UTF-8 strings, including the February 29 slot;
- the complete file may not exceed 32 KiB.

Run `node tools/namedays/convert_edge_namedays.mjs` from the project root to
regenerate the examples from the imported FusionEdge header files.

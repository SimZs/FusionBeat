# Using Station Manager

[Magyar](stationmanager_readme.hu.md) · [Back to FusionBeat](../README.md) · [Installation guide](../docs/INSTALL.md)

<p align="center"><a href="../docs/images/stationmanager.png"><img src="../docs/images/stationmanager.png" alt="Station Manager main window showing the playlist and logo search controls" width="599"></a></p>

1. Enter the radio’s IP address in **Radio IP**.
2. Choose **Read from radio** to load its playlist. Playback pauses while the list is being read.
3. Choose **Open list** to open a saved playlist. Use **Merge** to combine lists.
4. Under **Logo options**, set the size, quality and colour depth for logo uploads. In the **LOGO** menu on the right, **Find all missing** searches for every missing logo and **Find selected** searches for logos for the selected stations.
5. The buttons below the list let you edit stations. Choose **Add** to add a station. Use the **Radio Browser search** tab to browse internet stations, or enter a stream address directly on the **Manual URL** tab.

<p align="center"><a href="../docs/images/stationmanager_add.png"><img src="../docs/images/stationmanager_add.png" alt="Add a station using Radio Browser or a stream URL" width="516"></a></p>

## META ID / URL

Double-click a station’s **META ID / URL** cell. When adding a station, you can also fill in this field on the **Manual URL** tab.

| Field value | Artist and track title source |
| --- | --- |
| Blank | Metadata embedded in the audio stream |
| 1–9 digits, for example `198` | MyOnlineRadio |
| Icecast status URL, for example `https://example.org/status-json.xsl?mount=/live` | The server’s JSON response, refreshed approximately every 20 seconds |

Keep the audio stream address in **Link**. In **META ID / URL**, use an HTTP or HTTPS address of up to 255 ASCII characters. Encode spaces as `%20` and omit credentials and URL fragments (`#`).

Station Manager and the WebUI **Playlist editor** use the same fifth column in tab-separated FusionBeat V3 CSV files. Both preserve URLs when importing, saving and backing up playlists. Use Station Manager 0.5 or later for playlists containing metadata URLs, as older versions may discard them.

### Which source should you use?

This is the recommended order. The radio follows your **META ID / URL** setting and does not switch sources automatically.

1. **Embedded stream metadata (ICY or Ogg).** Start with the field blank. If the artist and title update correctly when the track changes, you’re all set. The metadata arrives with the audio, so the radio makes no extra network requests.
2. **Icecast META URL.** If the title is missing or stops updating, try [META Manager](#meta-manager). The radio checks the status page about every 20 seconds. When the server returns data for just the selected stream, the response is usually much smaller than the full MyOnlineRadio list.
3. **MyOnlineRadio ID.** If you can’t find a reliable Icecast source, enter the station’s numeric ID. About every 15 seconds, the radio downloads the current track titles for multiple stations and uses the ID to find yours. This usually uses more data.

## META Manager

Station Manager 0.7 can check whether a stream supplies track titles and look for other sources. All checks run on your PC. **Existing META IDs and URLs are protected.** You can still see the stream’s own title for these stations, but the manager skips them when searching for external sources.

### Start a check

In **META Manager**, choose how often to check the stream. **One sample** gives you a quick reading. If you suspect a title is stuck, choose **Check again after 3 minutes** or **Check again after 5 minutes**.

Then choose **Analyse selected stations** for the highlighted rows or **Analyse entire playlist** for the whole list.

1. The manager reads ICY metadata or Ogg FLAC and Ogg Vorbis tags directly from the stream.
2. If you requested a second check, it waits for the selected interval after the first pass, then compares the two samples.
3. If the META field is empty and the manager could not verify a title change, it checks the stream’s server for an Icecast status page.
4. If there is no direct match, it searches Radio Browser by station name and checks up to three other versions of the station. For example, an MP3 stream on a different server may provide titles for a FLAC stream.

### Read the results

| Status | Meaning |
| --- | --- |
| **Verified** | Two different, plausible track titles were detected. Listen to confirm that the title matches the audio. |
| **Unverified** | Only one usable title was found, or the title stayed the same. The same song may still be playing. |
| **Suspicious** | The text looks like a station name, an advert or an incomplete track title. |
| **Missing** | The manager found no title in the sample. |
| **Offline** | The manager could not sample the stream. Try again later. |

If the stream supplies reliable titles, leave the META field blank. **Protected** means the station already has an ID or URL. You can change it manually.

### Find META URL

To check Icecast status pages only, open **META Manager → Quick Find META URL (Icecast only)** and choose **Selected stations** or **Entire playlist**.

In either search, **Exact** indicates a source for the stream itself. An **Alternative** takes its title from a different stream. Compare the displayed title with what you hear before selecting it. A **Stream only** row shows a title but has no compatible Icecast URL, so it is for reference only.

1. Double-click a source or press Space to select one source per station. **Select exact matches** selects direct matches in bulk. **Clear selection** clears your choices.
2. **Apply** fills only empty META fields in your local list. **Undo** reverses the changes in one step.
3. **Save list** saves a file on your PC. **Write to radio** sends the playlist to your radio.

Station Manager was originally conceived and developed by **Scott Barber**.

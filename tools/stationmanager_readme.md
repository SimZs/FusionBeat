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
2. **Icecast META URL.** If the title is missing or stops updating, try [Find META URL](#find-meta-url). The radio checks the status page about every 20 seconds. When the server returns data for just the selected stream, the response is usually much smaller than the full MyOnlineRadio list.
3. **MyOnlineRadio ID.** If you can’t find a reliable Icecast source, enter the station’s numeric ID. About every 15 seconds, the radio downloads the current track titles for multiple stations and uses the ID to find yours. This usually uses more data.

## Find META URL

Starting with Station Manager 0.6, your PC can search public Icecast status pages. The search skips stations that already have a META ID or URL. **Apply** also leaves existing values untouched.

1. Select the stations you want to check and choose **Find META URL → Selected stations**. To scan the whole list, choose **Find META URL → Entire playlist**.
2. Check **Now playing**. An **Exact** result matches the audio stream. An **Alternative** points to another stream on the same server, which may carry a different programme. For example, if the FLAC stream has no track title, check that the MP3 stream is playing the same song.
3. Double-click a result or press Space to select one source per station. **Select exact matches** selects matching streams in bulk. **Clear selection** clears the choices.
4. Choose **Apply** to update the local list. **Undo** reverses the changes in one step. **Save list** writes a file to your PC and **Write to radio** sends the playlist to the radio.

If there are no results, the server may have no public status page or may not be sending a track title at the moment. The field stays blank.

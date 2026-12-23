# Marquee media API, version 1

`/api/v1` is the HTTP contract between a Marquee library and the things that
play from it: `marquee-server` (this repository, `src/server/`), Tape Machine's
`tape-machined`, the Marquee web app (`web/`), the desktop app's remote mode,
`marquee-roku` and the Android TV client. This file describes what
`marquee-server` answers; `tests/server/tst_media_server.cpp` and
`tests/web/browser.mjs` hold it to that.

All bodies are JSON (`Content-Type: application/json`) unless a route says
otherwise. Times are ISO 8601 in UTC with milliseconds. Errors look like
`{"error": "<code>", "message": "<sentence for a person>"}` with a matching
status; a `429` or `503` also carries `Retry-After` in seconds.

No response ever contains a filesystem path. Ids are opaque strings of letters,
digits, `-` and `_`.

## Running the server

```bash
marquee-server --library /home/alex/Videos/Movies --tv-library /home/alex/Videos/TV --name "Living Room"
```

| Option | Default | Meaning |
|---|---|---|
| `--library <path>` | the desktop app's folders | A Movies folder to serve (repeatable). |
| `--tv-library <path>` | | A TV Shows folder to serve (repeatable). |
| `--listen <address>` | `0.0.0.0` | Address to bind. Use `127.0.0.1` behind a tunnel or proxy. |
| `--port <n>` | `8420` | Port. |
| `--name <text>` | the host's name | Name shown to clients. |
| `--data-root <path>` | the app's data folder | Where the catalog, profiles, paired devices and HLS cache live. |
| `--ffmpeg`, `--ffprobe <path>` | found on `PATH` | `none` turns converted streams (or probing) off. |
| `--rescan-minutes <n>` | `15` | Rescan the library this often; `0` never. |
| `--hls-idle-seconds <n>` | `45` | Stop an HLS encoder this long after its last request. |
| `--web-root <path>` | the built-in copy | Serve the web app from a folder (for development). |
| `--list-devices`, `--revoke <id>` | | List or unpair devices and exit. Safe beside a running server on the same data root: it reads the change at the device's next request and ends that device's streams within seconds, and the device stays unpaired through later pairings and restarts. |

The server shares the desktop app's catalog, profiles and watch progress when
it uses the same data root, so progress made on a phone shows on the TV.
Update and restart the server with the desktop app. A server older than the
catalog does not start on it, and one left running from before an update
merges progress by its older rules, so a device could bring back a cleared
watch history.

The server speaks plain HTTP. Over the internet, put it behind something that
terminates TLS (an HTTPS tunnel or a reverse proxy) or reach it over a private
network such as Tailscale. A browser installs the web app only from `https://`
or from `localhost`.

## Authentication

Every route except `health`, `pair/start`, `pair/claim` and the web app needs
`Authorization: Bearer <token>`. A token is 256 random bits; the server stores
only its SHA-256 and compares in constant time. Tokens are never logged; the
access log omits query strings.

A device has a **scope**: `full` or `kids`. A Kids device sees only Kids
titles and Kids profiles on every route, and is refused the cloud routes.

### `POST /api/v1/pair/start`

Body: `{"device_name": "Pixel 8", "scope": "full" | "kids"}` (both optional;
`full` is the default).

Starts a pairing and makes a 6-digit code that lasts 5 minutes. Without a
bearer token the code is shown only on the server's console
(`"approval": "server-console"`). With a full device's token the response
carries the code itself (`"approval": "paired-device"`), so an already-paired
phone can approve a TV.

```json
{"pairing_id": "…", "expires_in": 300, "code_length": 6, "scope": "full", "approval": "server-console"}
```

Starts are limited per client address and in total (`429 rate_limited`).

### `POST /api/v1/pair/claim`

Body: `{"code": "123456", "pairing_id": "…"}` (`pairing_id` optional when one
pairing is pending).

```json
{"token": "mq_…", "token_type": "Bearer", "scope": "full", "device_id": "…", "device_name": "Pixel 8"}
```

A wrong code is `401 wrong_code`; five wrong codes end the pairing, and repeated
failures from one address or overall lock pairing for a while
(`429 rate_limited`). An old pairing is `410 expired`; a malformed code is
`400 bad_code`.

### `DELETE /api/v1/devices/{deviceId}`

Unpairs a device and ends its streams. `self` unpairs the caller. Only a full
device may remove another device.

### Stream tickets

`<video>`, Roku and other native players cannot send headers. For them,
`POST /api/v1/stream/{id}/ticket` returns a signed ticket good for six hours:

```json
{"ticket": "…", "expires_in": 21600, "stream_url": "/api/v1/stream/{id}?ticket=…"}
```

Pass it as `?ticket=…`. A ticket opens only its own title's stream, its
converted streams, subtitles and artwork, and carries the scope of the device
that asked for it. Unpairing the device ends its tickets.

## Profiles

A request acts for a profile when it sends `X-Marquee-Profile: <profileId>`
(or `?profile=`). The viewer's maturity is the lower of the device scope and
the profile's level. An unknown profile is `404 profile_not_found`; a Kids
device naming a grown-up profile is `403`.

### `GET /api/v1/profiles`

```json
{"profiles": [{"id": "…", "name": "Main", "avatar_icon": "…", "avatar_color": "purple",
               "maturity": "adult", "maturity_level": 3, "kids": false}]}
```

Maturity levels: `0 kids`, `1 family`, `2 teen`, `3 adult`. A Kids device gets
only Kids profiles.

## Health and capabilities

`GET /api/v1/health` (no token):
`{"status": "ok", "server": "marquee-server", "api": 1, "version": "3.x"}`.

`GET /api/v1/capabilities`:

```json
{"server": "marquee-server", "kind": "marquee-server", "name": "Living Room", "api": 1, "version": "3.x",
 "hls": true, "fmp4": true, "direct_play": true, "subtitles": ["srt", "vtt"], "story": true, "watch_state": true,
 "cloud_library": false, "scope": "full", "library_ready": true, "device_id": "…", "device_name": "…"}
```

`kind` is `tape-machine` for Tape Machine, which also sets `cloud_library`.

## Catalog

### `GET /api/v1/catalog[?cursor=<cursor>]`

Without a cursor the response is the whole catalog the viewer may see
(`"full": true`). With the cursor from an earlier response it holds only what
changed since, plus the ids that left (`"full": false`). A cursor from another
server run or another library is answered with the full catalog, so a client
just replaces its copy whenever `full` is true.

```json
{"cursor": "…", "full": true, "unavailable_sources": 0,
 "titles": [{"id": "m-1bee0adb63748fec", "kind": "movie", "title": "…", "sort_title": "…",
             "year": 2001, "duration_ms": 900000, "added_at": "…", "overview": "…",
             "genres": ["Drama"], "certification": "PG", "rating": 7.1, "director": "…",
             "cast": [{"name": "…", "character": "…"}], "collection": "…",
             "maturity": "family", "maturity_level": 1, "available": true,
             "container": "mp4", "direct_play": true, "size": 123456789, "story": false,
             "artwork": {"poster": true, "fanart": true, "thumb": false}},
            {"id": "e-…", "kind": "episode", "show_id": "s-…", "show_title": "…",
             "season": 1, "episode": 2, "episode_title": "…", "episode_overview": "…",
             "air_date": "…", "…": "…"}],
 "shows": [{"id": "s-…", "title": "…", "sort_title": "…", "year": 2010,
            "seasons": [1, 2], "episode_count": 20, "genres": [], "maturity": "teen",
            "maturity_level": 2, "available": true,
            "artwork": {"poster": true, "fanart": false}}],
 "removed": []}
```

Ids are stable and depend only on the title, not on where the library is
mounted: `m-` + 16 hex digits of a hash of the movie's folder, `e-` + a hash
of show name, season and episode, `s-` + a hash of the show name. Two servers
with the same library agree on every id.

`available: false` means the title's library root is offline right now; it
stays in the catalog and its progress is kept. Its stream, subtitles and
sidecar artwork answer `503 source_unavailable`, so a client lists the title
without offering to play it. A show is `available` while any of its episodes
is. `unavailable_sources` counts the offline roots. A client reads a title
without `available`, or a catalog without `library_available`, as available,
so a server that sends neither still plays everywhere; a client that reads
neither lists an offline title as playable, and its stream answers the 503.
Tape Machine sends no `available`. Its catalog's `library_available: false`
means it cannot read its library, and the desktop app treats every title of
that server as unavailable until it reads `true` again. While the first scan runs the catalog answers
`503 library_loading` with `Retry-After`.

### `GET /api/v1/artwork/{id}/{kind}`

`kind` is `poster`, `fanart` or `thumb`. The image is the sidecar file next to
the media (local artwork wins) or the downloaded copy, with an `ETag`.

## Playback

### `GET /api/v1/stream/{id}`

The file itself, with `Accept-Ranges: bytes`. A `Range` request gets
`206 Partial Content`; an unsatisfiable range gets `416`. `HEAD` works. Use it
when `direct_play` is true (MP4, M4V, MOV, WebM) and the client can decode it.

### `GET /api/v1/stream/{id}/info`

What ffprobe found: duration, video codec, and the audio and embedded subtitle
tracks (`index`, `language`, `codec`, `channels`, `title`), plus `hls` and
`fmp4` (whether the server can convert).

### Converted streams

A file the client cannot play as it is (an MKV, AC-3 or DTS audio, HEVC) is
converted on demand by ffmpeg: H.264 video (copied when it already is H.264,
otherwise encoded with a keyframe every 2 s) and stereo AAC from audio track
`audio`, beginning at `start` seconds. There are two forms of the same thing.

### `GET /api/v1/stream/{id}/fmp4[?audio=<n>&start=<seconds>]`

A fragmented MP4 (`video/mp4`, chunked), made while it is sent; for players
with Media Source Extensions, which is how the web app plays a converted
file. Its timestamps are the file's own: a stream begun at `start` holds the
film from the keyframe before `start`, at that time on the timeline, so a
player needs no offset and a seek to an unbuffered place is a new request
with a new `start`. The encoder runs only as fast as the client reads: a
client that stops reading (a paused player) holds it with nothing buffered on
the server beyond a few megabytes, and hanging up ends it. A body cut off by
the server (the device was unpaired, the server stopped) ends without the
last chunk, so the client can tell it from the end of the film.

The web app (`web/js/fmp4.js`) reads one such stream at a time, a fragment
at a time, and only while it extends the buffered range being played: it
stops reading a minute ahead of the playhead, drops a stream that feeds some
other range (after a skip back into older buffer), and opens a new one at
the end of the playhead's range when less than 20 seconds are left there.
Opening a stream drops whatever was buffered after its start, because the
new stream would write over it.

### `GET /api/v1/stream/{id}/hls/master.m3u8[?audio=<n>&start=<seconds>]`

The same conversion as HLS, for players without MSE (Safari on an iPhone
before iOS 17.1, TV players). It returns a master playlist once the first few
segments exist, so a player can start at once. The segment playlist grows as
the encoder works (`#EXT-X-PLAYLIST-TYPE:EVENT`, with
`#EXT-X-START:TIME-OFFSET=0` so a player starts at the beginning rather than
at the newest segment). Chromium's own HLS treats a playlist without an end as
live and jumps to its newest segment, so a Chromium-based client should use
`fmp4`.

Playlists and segments live under
`/api/v1/stream/{id}/hls/{session}/…` and carry the ticket in their URLs.
`DELETE /api/v1/stream/{id}/hls/{session}` stops the encoder. The server also
stops it when no request has come for `--hls-idle-seconds` (a paused player
keeps it by reading its playlist now and then), when the same device starts
another stream, and when the server stops.

No ffmpeg outlives the server: it stops them when it stops, and on Linux the
kernel kills them if the server crashes. A device has one converted stream at a time; at
most four encoders of either form run at once, and a fifth stops the one used
least recently.

### Subtitles

`GET /api/v1/subtitles/{id}` lists the sidecar `.srt` and `.vtt` files:

```json
{"id": "…", "subtitles": [{"index": 0, "language": "en", "label": "English", "format": "srt", "vtt": "0.vtt"}]}
```

`GET /api/v1/subtitles/{id}/{index}.vtt` delivers one as WebVTT (SRT is
converted); `{index}.srt` delivers the original.

### `GET /api/v1/story/{id}`

The branching map for an interactive film such as *Black Mirror:
Bandersnatch*: the map the desktop app plays from
(`resources/interactive/bandersnatch.json`: segments, choice moments and
preconditions) plus `title_id`. `404` for an ordinary title. The client keeps the story state
per profile.

## Watch state

### `GET /api/v1/profiles/{profileId}/watch-state[?since=<time>]`

```json
{"profile_id": "…", "server_time": "…",
 "entries": [{"id": "m-…", "position_ms": 754000, "duration_ms": 5400000,
              "watched": false, "updated_at": "2026-12-15T07:41:08.120Z"}]}
```

With `since`, only entries whose `updated_at` is after that time.
`updated_at` is the writer's own time, so progress that a device sends late
(it was offline) can be stamped before a `since` that a client has already
used. A client that pulls with `since` therefore pulls the whole state now and
then. The desktop app and the web app always pull the whole state.

### `PUT /api/v1/profiles/{profileId}/watch-state`

Body: `{"entries": [{"id", "position_ms", "duration_ms", "watched", "updated_at"}]}`,
at most 1000.

Each entry merges by `updated_at`: the newer write wins and the stored time is
the entry's own, so sending the same entries twice, or in any order, ends in the
same state. An `updated_at` in the future counts as now. An entry at position 0
that is not watched is no progress: no resume point, and not in Continue
Watching. Mark Unwatched sends one, and so does a cleared watch history.

A desktop app that shares the server's data root may have cleared the
profile's watch history. An entry stamped before that clear is stored as the
clear itself: position 0, not watched, at the clear's time. It is `applied`
when that changes what is stored and `stale` when the clear is stored already,
and `entries` shows what is stored. The desktop player's rules apply:

- A title is watched at 90 % or inside its last five minutes (`watched: true`
  also marks it); a watched title resumes from the start.
- A position is a resume point only past two minutes of a title at least five
  minutes long; anything else is ignored (`not_a_resume_point`).
- Progress never expires.

```json
{"applied": ["m-…"], "ignored": [{"id": "m-…", "reason": "stale" | "unknown_title" | "not_a_resume_point"}],
 "entries": [ /* the stored state of every entry sent */ ]}
```

## Cloud library

Tape Machine answers these when `cloud_library` is true; `marquee-server`
answers `404 cloud_library_unavailable`, and both refuse a Kids device with
`403`.

- `GET /api/v1/cloud/search?q=<text>` → `{"results": [{"id", "title", "year", "kind", "overview"}]}`
- `POST /api/v1/cloud/requests` with `{"id", "title", "kind"}` → `202 {"job": {…}}`
- `GET /api/v1/cloud/jobs` → `{"jobs": [{"id", "title", "status", "progress"}]}`
- `DELETE /api/v1/cloud/jobs/{jobId}` → `{"job": {…, "status": "cancelled"}}`

## The web app

Every path outside `/api/` is the web app (`index.html`, `sw.js`,
`manifest.webmanifest`, scripts, styles and icons), built into the binary from
`web/`. Hidden files and anything that climbs out of the web root are `404`.
The page is served with a strict Content Security Policy (scripts only from the
server itself, no inline script).

The API answers cross-origin requests (`Access-Control-Allow-Origin: *`), so a
web app served by one server can use another. Credentials travel only in the
`Authorization` header, never in cookies.

# Marquee roadmap

Product decisions (Decided) and engineering proposals (Suggested). A suggestion moves to Decided only when approved. A build job removes the part it built.

## All-OS desktop, media-server streaming, mobile web, and Tape Machine cloud integration

### Decided (2026-12-14)
- Run the Marquee v3 desktop application (`C++23 + Qt 6/QML + libmpv + SQLite`) across all desktop operating systems (Linux, macOS, and Windows).
- Optionally stream media, artwork, subtitles, and catalog metadata from a media server over a local network, Tailscale, or HTTPS tunnels alongside local drives.
- Create a mobile-OS-agnostic version of the Marquee platform for phones and tablets.
- Integrate Tape Machine's self-hosted and cloud library capabilities directly into Marquee.

### Suggested
- All-OS desktop builds: keep one shared `marquee_core` C++23/Qt 6/QML/libmpv codebase and add clean platform seams (`AppPaths`, drive/mount readiness, OpenGL/Metal/D3D render surface wiring for libmpv, and reproducible CMake packaging scripts and CI workflows for Linux `x86_64`/`ARM64`, macOS `.app`/`.dmg`, and Windows `.exe`/installer). Keep the frozen `Marquee/` Swift v2 directory read-only.
- Optional media-server streaming: model remote HTTP/HTTPS media servers (LAN, Tailscale, Cloudflare Tunnel, or reverse proxy, authenticated via bearer token or short pairing code) as named sources alongside local filesystem folders. Stream media directly through `libmpv` HTTP byte-range or HLS URLs, sync per-profile watch state when online, and preserve cached SQLite catalog rows and local watch progress when the server or tunnel is unreachable.
- Mobile-OS-agnostic platform: ship an installable zero-framework Progressive Web App (PWA) served by a lightweight standalone Marquee HTTP media server (and compatible with `tape-machined`'s `/api/v1/...` media contract) so Android, iOS, and iPadOS devices get full profile-safe browsing, Kids certification filtering, Continue Watching, movie-only Play Something, touch playback (-10 s / +30 s / scrub / subtitles / audio tracks / Next Episode / Bandersnatch branching playback), and Media Session lock-screen controls at 320, 360, and 390 px widths with no sideways scroll.
- Tape Machine cloud integration: connect Marquee to `tape-machined` solely through an open JSON/HTTP media and cloud-library API (`/api/v1/catalog`, `/api/v1/stream`, `/api/v1/profiles`, `/api/v1/cloud/library` search, request, and ingest queue status) so Marquee surfaces cloud search, remote requests, and live ingest progress whenever connected to a Tape Machine server while keeping all acquisition internals outside this public repository.
- Risk: high-latency tunnels stall synchronous probes, and mobile browsers reject raw MKV or AC3 tracks that desktop `libmpv` plays natively. Answer: keep all network discovery and sync off the UI thread with short timeouts and cached SQLite state, let desktop `libmpv` direct-play original containers via HTTP Range, and use on-demand server remux/HLS AAC streaming for mobile browser playback.

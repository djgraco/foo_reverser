# Changelog

## 1.1

- Add experimental macOS support (Intel and Apple Silicon) using the existing PCM, HTTP, playlist and decoder logic with native macOS file paths and mounted-volume checks.
- Add native Cocoa preferences backed by the existing configStore keys, with immediately applied settings, labeled controls and reset.
- Add an Xcode 26 universal build, native macOS optimized and diagnostic core/filesystem tests, architecture-checked bundle packaging and combined Windows/macOS CI artifacts. Final versioned artifacts are manually requested and never published automatically. In-foobar2000 macOS and VoiceOver integration remain unverified.

- Add experimental Windows ARM64EC build, architecture-checked package layout and native core-test CI job. In-foobar2000 integration on Arm remains unverified.

- Configure independent base names for new playlists and the dedicated playlist; both default to Reversed and existing dedicated settings are preserved.
- Improve native preferences accessibility: separate labels and keyboard access keys for the name fields, without an unrelated dialog description.

- Added support for files on network shares (UNC paths).
- Added source-change checks when preparing audio from network shares. Cached metadata is reused only for the decoded subsong.
- Support bounded HTTP/HTTPS file snapshots: download the full validated response to temporary local storage before audio decoding; reject live, incomplete and unbounded responses.
- Normalize HTTP status lines returned by the foobar2000 HTTP client, accept a single 206 range only when it covers the complete file, and use audio MIME fallback for generic download endpoints; improve status diagnostics.
- Add an independent maximum HTTP download size (2048 MiB default), and apply the existing total PCM limit to all HTTP sources without changing its stored setting or default.
- Allow local audio files with an unknown duration by decoding to EOF, with a configurable total PCM cache limit (8192 MiB by default) independent of the existing RAM cache limit. Internet streams remain unsupported.
- Report the calculated duration from the completed reverse cache and request a playback information update for initially unknown-length sources.
- Publish the exact completed PCM duration for initially unknown-length and HTTP sources to the virtual track's foobar2000 metadata cache, in addition to playback information updates. This addresses missing playlist duration and seeking.

## 1.01

- Added a configurable maximum RAM cache size in Advanced Preferences (64 MiB by default; 0 uses disk storage only).
- Simplified the decoder display name to Reverse Player, preserving its identity and existing settings.

## 1.0

First public release.

- Reverse playback and conversion of local audio files.
- Sample-accurate seeking in reversed audio and hybrid memory/disk caching.
- Reverse to a new or reusable dedicated playlist, or reverse selected tracks in place with Undo support.
- Instant Play reverse command that preserves the playback queue and playlist contents.
- Configurable playlist destination, dedicated playlist name, and track order.
- Original metadata, sample rate, and channel layout retained; source files are never modified.
- Native preferences, keyboard shortcuts, dark mode and NVDA accessibility.
- Windows x86 and x64 builds.

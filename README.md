# Reverse Player (foo_reverser)

Reverse Player is a foobar2000 component for playing and converting audio in reverse without modifying the original files.

## Installation

Download the component from [GitHub Releases](https://github.com/djgraco/foo_reverser/releases) and install it through foobar2000.

**Requirements:** foobar2000 2.0 or newer for Windows (x86 or x64). Tested with foobar2000 2.26.5.

An experimental ARM64EC build for foobar2000 on Windows 11 on Arm is included in the same component package. Native core tests have passed in CI; loading the component in foobar2000 and manual playback, seeking and accessibility on Arm have not been independently verified.

The experimental macOS port targets foobar2000 2.6 or newer on macOS 11 or later (Intel and Apple Silicon). The universal component is packaged alongside the Windows DLLs in the same .fb2k-component. Native Intel and Apple Silicon core/filesystem tests (optimized and memory diagnostics) and the universal build have passed in CI. Actual loading, playback, conversion, networking, shortcuts and VoiceOver still require testing with foobar2000 on a Mac. The bundle is ad-hoc signed, not Developer ID signed or notarized.

## Usage

Select one or more tracks and open **Utilities > Reverse Player** in the context menu.

- **Reverse** — sends reversed tracks to a new or dedicated playlist.
- **Reverse in place** — replaces selected playlist entries with their reversed versions. On locked playlists and autoplaylists, tracks are sent to the dedicated playlist instead.

To play a track in reverse immediately without modifying any playlist, select it and choose **Playback > Play reverse**. Existing playback queue entries are preserved.

Reversing an already reversed track restores its original direction.

To export reversed audio, select the reversed tracks and use foobar2000's Converter.

## Preferences

Open **Preferences > Tools > Reverse Player**.

- **Create a new playlist** — creates a separate playlist using **New playlist name** (default: Reversed).
- **Append to a dedicated playlist** — adds reversed tracks to a reusable playlist.
- **New playlist name** — sets the base name for each separate new playlist.
- **Dedicated playlist name** — sets the base name when creating or recreating a dedicated playlist, including the fallback for Reverse in place. Both name fields are independent, always editable, and default to Reversed.
- **Reverse track order** — also reverses the order of the selected tracks.

Under **Preferences > Advanced > Tools > Reverse Player**, set **Maximum RAM cache size (MiB)** per decoding instance. The default is 64 MiB; 0 uses temporary disk storage only.

**Maximum PCM cache size for unknown-length or HTTP sources (MiB)** limits total decoded PCM (RAM or disk) for unknown-length local or network-share files and all supported HTTP/HTTPS files. The default is 8192 MiB (8 GiB). Known-length local or network-share files are not subject to this additional limit.

**Maximum HTTP download size (MiB)** limits the encoded file size before decoding. The default is 2048 MiB (2 GiB). Both total-size settings allow 1–65536 MiB. Exceeding either limit stops preparation without playing or converting partial audio.

## Keyboard shortcuts

Keyboard shortcuts for Reverse, Reverse in place and Play reverse can be assigned in **Preferences > Keyboard Shortcuts**.

The component uses native controls. On Windows, Apply/OK commits preferences and Cancel discards pending changes; on macOS the SDK uses a native preferences controller with immediately applied settings and a Reset to defaults button. VoiceOver and keyboard navigation on macOS are intended but not independently verified.

## Notes

- Original audio files and their tags remain unchanged.
- Reversed tracks preserve the original sample rate, channel layout and metadata.
- Virtual reversed tracks are read-only.
- Long recordings may require additional preparation time and temporary disk space.
- Local audio files and ordinary seekable files on network shares (UNC paths or network drives recognized by foobar2000 on Windows; mounted regular files on macOS) are supported with either a known or an unknown duration if the source decoder reaches EOF. Canonical file URLs are kept intact; the source is decoded directly via the network filesystem, without downloading a separate encoded copy. Size and available modification times are checked before and after preparation. Once the PCM cache is ready, reversed playback and seeks read the cache, not the share.
- Direct HTTP/HTTPS audio files with a positive, unambiguous Content-Length and a complete HTTP 200 response (or HTTP 206 covering the entire representation) are downloaded into an anonymous temporary file before decoding. Each playback or conversion downloads anew; no persistent download cache is kept. The temporary source file is released after PCM preparation or failure.
- On macOS, absolute file paths and compact home paths (file://~/...) are supported; mounted network volumes are identified by real filesystem flags, not by their /Volumes prefix. Windows file URLs and Mac file URLs are not interchangeable. Direct smb:// URLs are not supported; mount the share first.
- Live internet radio, playlists (including HLS/DASH), incomplete or multipart range responses, chunked transfers, encoded HTTP bodies, and multi-subsong HTTP files are not supported. The HTTP client must expose the final URL and response headers. HTTPS-to-HTTP final redirects are rejected.
- HTTP metadata-only reads use already cached source metadata or a filename fallback without fetching the body. The final metadata and duration become available after preparation. Signed or private URL queries remain reversible inside the virtual playlist entry; do not share playlists containing sensitive links. HTTP requests, timeouts and redirects are managed by foobar2000. Network-share access, credentials and cancellation depend on the host operating system and the foobar2000 filesystem; Reverse Player does not store share credentials.
- For unknown-length sources, the actual duration is available after preparation and published to the virtual track's foobar2000 metadata cache as well as playback information. Displayed duration and seeking have been confirmed for local unknown-length files and two HTTP download endpoints in foobar2000 on Windows x64; in-app macOS and ARM64EC verification remains pending.

## License

GNU General Public License v3 with a foobar2000 linking exception.

## Author

DJ Graco

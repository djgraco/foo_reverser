# Reverse Player (foo_reverser)

Reverse Player is a foobar2000 component for playing and converting audio in reverse without modifying the original files.

## Installation

Download the component from [GitHub Releases](https://github.com/djgraco/foo_reverser/releases) and install it through foobar2000.

**Requirements:** foobar2000 2.0 or newer for Windows (32-bit or 64-bit). Tested with foobar2000 2.26.5.

## Usage

Select one or more tracks and open **Utilities > Reverse Player** in the context menu.

- **Reverse** — sends reversed tracks to a new or dedicated playlist.
- **Reverse in place** — replaces selected playlist entries with their reversed versions. On locked playlists and autoplaylists, tracks are sent to the dedicated playlist instead.

To play a track in reverse immediately without modifying any playlist, select it and choose **Playback > Play reverse**. Existing playback queue entries are preserved.

Reversing an already reversed track restores its original direction.

To export reversed audio, select the reversed tracks and use foobar2000's Converter.

## Preferences

Open **Preferences > Tools > Reverse Player**.

- **Create a new playlist** — creates a separate playlist named Reversed.
- **Append to a dedicated playlist** — adds reversed tracks to a reusable playlist.
- **Dedicated playlist name** — specifies the name of the dedicated playlist.
- **Reverse track order** — also reverses the order of the selected tracks.

Under **Preferences > Advanced > Tools > Reverse Player**, set **Maximum RAM cache size (MiB)** per decoding instance. The default is 64 MiB; 0 uses temporary disk storage only.

**Maximum PCM cache size for unknown-length sources (MiB)** limits the total decoded PCM size (RAM or disk) when a local source does not report its duration. The default is 8192 MiB (8 GiB). Sources with a known duration are not subject to this additional limit. Exceeding it stops decoding without playing or converting partial audio.

## Keyboard shortcuts

Keyboard shortcuts for Reverse, Reverse in place and Play reverse can be assigned in **Preferences > Keyboard Shortcuts**.

The component uses native, keyboard-accessible controls.

## Notes

- Original audio files and their tags remain unchanged.
- Reversed tracks preserve the original sample rate, channel layout and metadata.
- Virtual reversed tracks are read-only.
- Long recordings may require additional preparation time and temporary disk space.
- Local audio files with either a known or an unknown duration are supported if the source decoder reaches EOF. Internet streams and UNC paths are not supported.
- For unknown-length sources, the actual duration is available to the decoder after preparation; the displayed duration and seekbar depend on how the foobar2000 core handles its updated information.

## License

GNU General Public License v3 with a foobar2000 linking exception.

## Author

DJ Graco

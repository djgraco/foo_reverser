# Reverse Player (foo_reverser)

An independent foobar2000 component by DJ Graco for playing and converting audio in reverse.

**Development status:** the reverse PCM input decoder is implemented, including the hybrid RAM/disk cache, SDK file adapter and sample-accurate seeking in the reversed stream. The native playlist context-menu commands are implemented. The create-new and reusable dedicated playlist modes have been tested in foobar2000. Manual tests of in-place replacement are still pending; this is a development build, not a user-ready release.

## Reverse decoding

- The decoder handles only the independent virtual scheme `reverser://`, followed by the hex-encoded canonical UTF-8 source path. The source subsong ID is retained separately by foobar2000.
- The initial implementation accepts finite-duration local drive-rooted files only. Network streams, unknown/infinite duration, UNC paths and changing PCM formats are not supported.
- The original decoder is selected through foobar2000's input manager. The source is decoded once from start to EOF (no looping, source seeking or DoP), using native PCM precision without extra resampling, gain adjustment or dither by Reverse Player. Source decoder options still apply.
- The cache defaults to 64 MiB per instance and spills into a temporary file through the SDK. It is local to the decoder instance and published only after successful full decoding. Startup latency and temporary disk usage therefore depend on the source length.
- Reverse output preserves frame alignment, rate and channel layout. Seeking is based on the actual decoded frame count. Source metadata is preserved, except the forward PCM MD5 technical info is removed and a `reversed` technical field is added. Virtual tracks are read-only; the source file is not modified.
- This implementation has not yet been tested inside foobar2000, including virtual path handling, decoder compatibility and Converter integration.

## Using the context menu

1. Select one or more local tracks in a foobar2000 playlist.
2. Open the context menu (keyboard: Shift+F10 or Context Menu key).
3. Open **Utilities > Reverse Player** and choose one of the following commands:
   - **Reverse**: sends the reversed entries to the destination selected in Preferences, activates it and selects and focuses the new entries.
   - **Reverse in place**: replaces selected rows of an editable, ordinary active playlist in place, independently of the destination preference. Unselected rows and the total item count remain unchanged, including duplicate tracks and noncontiguous selections. Selection and focus remain on their original positions. One undo point covers the entire replacement batch. Autoplaylists, locked playlists, library invocations, and any invocation whose active-playlist selection cannot be verified fall back to the dedicated playlist. A generic keyboard invocation must also identify its selection as coming from the active playlist.
4. Neither command starts playback automatically.
5. Play the entries normally, or use foobar2000's Converter to export reversed audio.

By default the selected track order is preserved. Duplicates and subsong IDs are always preserved. Applying the same command to an already reversed entry produces an entry for its original track, not a nested reverse decoder. A mixed selection toggles each selected track individually. Unsupported path types disable the command for the entire selection; the decoder validates the actual local file and duration later. The source files are left untouched. Track information is requested asynchronously after inserting or replacing entries, without decoding audio at menu invocation.

### Play reverse (experimental one-shot playback)

**Playback > Play reverse** plays an indicated track in reverse using foobar2000's native playback queue, without creating or changing any playlist or explicitly switching playlists. The source file and the original playlist entry stay unchanged. Play reverse does not use either playlist destination setting or the Reverse track order setting.

In the main Playback menu, the single selected track is used, or the focused selected row if multiple rows are selected. If nothing is selected, the focused row is used when available. There is also a keyboard-shortcut-only context command under Utilities > Reverse Player, available in the Context, Context / Playlist and Context / Now playing shortcut categories. For a multi-selection in a context that cannot identify the focused playlist row safely, the command refuses to choose a track arbitrarily. The ordinary Reverse and Reverse in place commands remain visible in the context menu; Play reverse is not shown there.

The command places the temporary virtual track at the front of the native playback queue and asks the core to start the next track immediately, even when playback is stopped or paused. Existing entries retain their original ordering, duplicates, subsong IDs and playlist-row associations. After the temporary track, foobar2000 continues its existing queue, or normal playback sequence when the queue is empty. The empty-queue behavior was verified inside foobar2000 in the initial integration build.

The SDK has append/remove operations rather than atomic prepend. The component verifies each queue entry and copies it before removing its old occurrence; the original queue is never flushed. A nonempty queue needs space for both the temporary track and one rotation entry. If there is not enough room or an existing entry cannot be verified, the command refuses safely. If an SDK operation fails, the component attempts to restore the original queue; if it cannot verify restoration or detects an unexpected change, it stops and warns the user to check the queue. Nonempty-queue integration is pending in-foobar2000 testing.

### Playlist preferences

Open **Preferences > Tools > Reverse Player**.

**Playlist destination** (for the Reverse command):

- **Create a new playlist** (default): each invocation creates a separate playlist named Reversed, or Reversed (2), etc. if the name is already in use.
- **Append to a dedicated playlist**: on first use, the component creates a uniquely named playlist using the configured **Dedicated playlist name** (default: Reversed). If that name is already in use, it uses the next numbered name (Reversed (2), etc.). Subsequent invocations append to that same playlist without removing its existing items. The destination is remembered by foobar2000's playlist GUID, not its name or position; renaming or moving it does not change the destination. A previously existing playlist with the same name is not adopted. If the dedicated playlist is removed, locked, or becomes an autoplaylist, the component creates a new dedicated playlist. An undo point is created before appending to an existing dedicated playlist.

**Dedicated playlist name**: defines the base name for a new or recreated dedicated playlist. It is always editable because the dedicated playlist is also the fallback for Reverse in place, even when Reverse is set to create a new playlist. Blank or whitespace-only values use Reversed. Custom UTF-8 names are supported. Changing this setting does not rename an existing playlist or adopt a same-name playlist; you can rename the dedicated playlist manually and it will still be recognized by GUID.

**Reverse track order**:

- Unchecked (default): A, B, C become reversed A, reversed B, reversed C.
- Checked: A, B, C become reversed C, reversed B, reversed A.

The order setting affects only the selected batch of tracks. In append and create-new modes it affects only the newly added entries. With Reverse in place it reverses the order within the selected positions, without moving any unselected tracks. Applying the same reverse command twice to the same selection with the same order setting restores the original locations and order. The setting does not affect PCM precision, caching or seeking.

The native controls save settings with Apply or OK, and Cancel discards unapplied changes. Reset previews all defaults until applied. The existing track order preference is retained across upgrades. The settings take effect on the next invocation; no restart is required.

The original tags are retained. When no non-empty TITLE is available, the virtual track uses the original filename (including its extension) as its TITLE, without a prefix. This does not write tags to the source file; Converter may include the fallback title when transferring metadata. The virtual path itself is still hex-encoded, so fields or views displaying the raw path or filename may show that encoded value. Previously cached virtual track information may need to be reloaded.

## Initial manual test checklist

- Install the combined component package from a successful Build workflow in a test foobar2000 installation. Use the architecture normally installed.
- Select a short WAV or FLAC, invoke the context-menu command with the keyboard, check the new playlist and listen to the result. Verify the original playlist remains intact.
- Test seeking to start, middle and end; stop during preparation of a longer file; then play another track.
- Test a selection with multiple tracks in both playlist-order settings, a track with a nonzero subsong ID if available, and applying the command a second time to restore original locations and order. Confirm that the setting is saved after restarting foobar2000. Verify migration from an older build with the checkbox enabled, keyboard/NVDA operation, Apply, Cancel, Reset, and both light and dark modes.
- Test both insertion modes, including repeated appends from different source playlists and from the dedicated playlist itself. Verify that only the newly appended items are selected, the first is focused, and previous items remain unchanged. Test renaming and reordering the dedicated playlist, restarting foobar2000, deleting the playlist, Undo/Redo, a pre-existing same-name playlist, and a locked or autoplaylist destination. Confirm that changing back to create-new mode retains the remembered dedicated destination for later use. Test the dedicated name field (native label, enabled in both modes, custom and Unicode names, blank/whitespace fallback, name collisions, Apply/Reset/Cancel, behavior after changing the name with an existing destination).
- Test in-place replacement on an ordinary playlist: noncontiguous selections, unselected duplicate tracks, subsong IDs, mixed reversed and normal entries, both track-order settings, repeated reversal, preserved focus and selection, Undo/Redo, and invoking while a track is playing. Verify fallback to the dedicated playlist from the media library, an autoplaylist or a locked playlist, including a same-handle selection in another context. Test both commands with their own keyboard shortcuts, including the previous Reverse shortcut after upgrading, and verify that Reverse in place is independent of the two radio settings. Test Apply/Reset/Cancel and retaining the chosen mode after restart.
- Test experimental Play reverse with an empty playback queue, from stopped, playing and paused states. Verify the main Playback menu and all shortcut contexts, focused row in a multi-selection, playback of the original direction when returning to the same ordinary playlist item, seek/pause/stop, and unchanged playlist count, content and undo history. Confirm the temporary queue item is consumed and subsequent playback behaves normally. With a nonempty queue, verify immediate reverse playback, then unchanged queue order, playlist associations, duplicate entries and normal continuation; test stopped and paused playback, multiple playlists, and a queue with insufficient space.
- Convert a reversed 16- or 24-bit lossless test file without DSP, ReplayGain or dither and compare whole PCM frames to an independently reversed result. Test stereo channel order and a longer file that exceeds the RAM cache.
- Verify that newly created virtual tracks can be saved and reopened, that source tags are not modified, and that actual temporary-file resources are released after stopping or completing decoding.

## Build

- foobar2000 SDK 2026-12-03 (downloaded from the official site, verified against the pinned SHA-256).
- Visual Studio 2022 / MSVC v143, C++20, Windows 10 SDK.
- Windows x86 (Win32) and x64.
- The build compiles and runs the standalone PCM, cache, virtual path, selection/subsong and decode lifecycle tests for both architectures before building the DLL.
- GitHub Actions first runs the portable core tests on Linux with AddressSanitizer, LeakSanitizer and UndefinedBehaviorSanitizer. Both Build and Release require these checks to pass. The Windows builds then run their native MSVC tests. This does not yet test the DLL inside foobar2000.
- Run the **Build** workflow from the Actions tab, or push a change to the repository. Pull requests also build.
- Download the `foo_reverser-component` artifact from a successful run. It contains a single `foo_reverser.fb2k-component` package for both architectures and its SHA-256.

To build locally, install the Desktop development with C++ workload (including MSVC v143 and Windows SDK), 7-Zip, and Python 3.10 or later, then run from the repository root in Windows PowerShell:

    powershell -NoProfile -File scripts/build.ps1

The script writes binaries to `build/Win32/Release` and `build/x64/Release`, and the package to `dist/`.

## Releases

Publish the release manually on GitHub using a tag such as `v1.0` or `v1.0-beta.1` for the tested commit. The separate **Release** workflow builds the tagged source for x86 and x64 and attaches the versioned component and its SHA-256 to that existing release. For example, tag `v1.0` produces:

- `foo_reverser-1.0.fb2k-component`
- `foo_reverser-1.0.fb2k-component.sha256`

The package contains the same unversioned DLL names as the test build. The release tag determines the asset filenames, not the component version embedded in the DLL; update that version in `src/component.cpp` before publishing. Release assets appear only after the workflow succeeds. It does not create releases or overwrite existing assets. This workflow requires releases that allow adding assets after publication (not immutable releases).

## Development goals

- Use foobar2000's input decoders and preserve decoded PCM precision, sample rate, channel layout and frame alignment.
- Support reverse playback, seeking and conversion with bounded memory usage.
- Provide accessible keyboard and NVDA interaction.
- Use the independent component ID `foo_reverser`; the virtual path scheme is `reverser://`.

The minimum supported foobar2000 version is not finalized. No license for our own source code has been selected yet. The downloaded SDK remains subject to its own licenses.

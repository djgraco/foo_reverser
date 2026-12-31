# Reverse Player — Developer documentation

Independent implementation; component ID `foo_reverser`, virtual path scheme `reverser://`.

## Compatibility and status

- SDK version 2026-12-03, target API level 81 (foobar2000 2.0). `configStore` and playlist GUID support require foobar2000 2.0. The optional network-file attribute introduced in 2.25 is checked for availability.
- Windows x86/x64 builds and automated tests passed in GitHub Actions Build #13 for commit `e9ccd62291d7b4286f19d384cbd468a4370ebcc4`. Manual integration testing was performed on foobar2000 2.26.5 under Windows with NVDA; older 2.x versions have not been independently tested.
- User-confirmed behavior includes metadata display, conversion, read-only virtual tracks, both playlist destination modes, dedicated playlist GUID persistence across rename and restart, in-place replacement and Undo, and Play reverse with empty/nonempty queues, duplicate queue entries and normal continuation.
- Autoplaylist/locked-playlist fallback, individual shortcut contexts and near-capacity queue behavior are not all confirmed in actual foobar2000 use. The automated tests cover selection matching, queue capacity and recovery from simulated API failures; the checklist below remains useful for regression testing.
- For a nonempty queue the SDK offers no atomic prepend. The component may refuse if there is not enough space for safe rotation. In an exceptional API failure it attempts recovery and explicitly warns if exact restoration cannot be verified.

## HTTP/HTTPS snapshots

- The URL layer accepts direct HTTP/HTTPS file URLs, rejects embedded authority credentials and obvious playlists, and preserves exact URL bytes, including query strings. HTTP virtual locations use subsong 0 only, mapping to the one native subsong of the completed snapshot. Menu eligibility is lexical and never requests the network.
- Info-only opening reads cached source metadb information or uses a filename fallback without fetching the body. The virtual entry is read-only and reports source stats, not the temporary file timestamp.
- Decode initialization sends GET with Accept-Encoding: identity through the SDK. It requires a final URL, status 200, exactly one positive Content-Length and a matching SDK size if available. Final HTTPS-to-HTTP redirects, non-HTTP destinations, range responses, transfer encodings, encoded bodies, ICY, obvious playlists and known non-audio MIME types are rejected. This validates the exposed final response, not every intermediate redirect hop; TLS, redirects and network timeouts are managed by foobar2000. It is not content authentication; a server can mislabel content.
- **Maximum HTTP download size (MiB)** is 1–65536 MiB, default 2048 MiB, independent of the total PCM and RAM limits. The SDK creates an anonymous disk-backed temporary file only after validation. The copy uses a 64 KiB buffer, cancellation checks, 64-bit byte accounting, exact-length and EOF verification, then validates the temporary size and rewinds it. Read/write failures or cancellation discard the temporary snapshot.
- The input manager gets a read-only seekable file hint, MIME and a sanitized extension from the final URL, original URL fallback or known MIME. A synthetic tempfile path replaces the remote URL and redirector inputs are excluded. Inputs ignoring the file hint may fail instead of reopening the URL. The actual metadata/length, subsong count and PCM constraints come from the snapshot decoder, not cached information. The compressed temporary file and source decoder are released after full PCM preparation, on cancel or on failure. Reinitialization downloads anew rather than reusing a stale source.
- Completed metadata and exact PCM duration are exposed through get_info, the existing dynamic/live-info update paths and a forced metadb hint for the virtual entry. HTTP API interoperability, temporary-file lifetime, metadata/seekbar and Converter behavior require Windows integration tests. A user-configured URL can contain private query data; the reversible virtual URL is not encryption.

## Network filesystem shares (UNC)

- Canonical Windows UNC file paths and their extended-length forms (including `file://\\server\share\file` and `file://\\?\UNC\server\share\file`) are accepted and carried through the original virtual URL encoding, with subsong IDs preserved. Share roots, device namespaces, obvious named-pipe/mailslot paths, ambiguous components and alternate data streams are rejected. The menu remains a lexical check with no network I/O.
- An explicit UNC path is recognized even if an older SDK marks it remote; a drive-rooted path is classified as a network share only when the SDK separately reports the network attribute without the remote attribute. Other remote drive paths are still rejected. On older SDKs a mapped drive may be treated as an ordinary local drive, as before. Windows and foobar2000 handle share authentication and protocol details.
- In the network-share path, opening validates a readable, seekable file handle of positive known size, consistent with the filesystem statistics. The original source decoder is selected through the input manager with that read-only handle and the real file path, preserving decoder priorities and subsongs. No separate encoded temporary download is made, and no new configuration is needed. Known-duration files follow the ordinary PCM policy; unknown-duration files use the existing bounded PCM policy.
- Before decode initialization and immediately before publishing the PCM cache, the code checks the path and the opened handle for size and available modification-time consistency. Loss of access, changed size, changed or disappearing previously known timestamps, or cancellation aborts preparation. An absent timestamp at the initial observation is allowed. Decoder and filesystem I/O failures follow the normal SDK exception path. The completed cache is never available to playback before checks finish.
- The checks detect observed changes and access failures, not every possible undetected mutation or a third-party decoder returning premature EOF without reporting an error. File contents are not locked or cryptographically hashed; SMB timeouts and abort responsiveness are controlled by the underlying filesystem. Once ready, reverse playback/seek uses the PCM cache only, and the same decoder instance can report cached metadata and stats without more network reads. Native decoder/handle ownership lasts until the input instance closes, as with local files.
- Actual SMB and mapped-drive integration, disconnect/cancellation and cache lifetime require manual Windows testing. Portable fixtures simulate classification, changed file identity, lost access, cancellation before cache publication, retry and playback/seek without repeating source validation.

## Reverse decoding

- The decoder handles only the independent virtual scheme `reverser://`, followed by the hex-encoded canonical UTF-8 source path. The source subsong ID is retained separately by foobar2000.
- The decoder accepts local drive-rooted and supported network-share files, including those for which the source decoder reports a duration of zero (unknown or infinite per SDK). The source must pass the applicable file, size and network checks and reach EOF. Negative or non-finite reported durations remain invalid. Live streams and changing PCM formats are not supported. Finite HTTP/HTTPS files use the separate snapshot path above.
- The original decoder is selected through foobar2000's input manager. The source is decoded once from start to EOF (no looping, source seeking or DoP), using native PCM precision without extra resampling, gain adjustment or dither by Reverse Player. Source decoder options still apply.
- The cache limit is configurable in **Preferences > Advanced > Tools > Reverse Player > Maximum RAM cache size (MiB)**: 0–1024 MiB on x86, 0–4096 MiB on x64, default 64 MiB. The limit is read once per decode initialization, counts allocated PCM storage (not decoder overhead or source file size), and is independent for each decoder instance. No full-size allocation is made up front. Zero uses a temporary file from the first nonempty PCM chunk; exceeding the limit or a RAM allocation failure spills to temporary file storage through the SDK and releases cached PCM RAM. The completed cache is published only after successful full decoding. Startup latency and temporary disk usage depend on decoded audio size.
- **Maximum PCM cache size for unknown-length or HTTP sources (MiB)** is a separate total decoded PCM limit, 1–65536 MiB on both architectures, default 8192 MiB (8 GiB). It is snapshotted for each decode initialization. It counts valid native PCM bytes, whether in RAM or on disk, not compressed file size or total process memory. A chunk that would exceed the budget fails before any PCM allocation or write by the cache, discarding the incomplete decode and releasing its pending cache. Exactly reaching the limit is allowed if the decoder reaches EOF without further PCM. Only local or network-share files with a known positive finite duration bypass this additional cap. Every HTTP source is capped, even if its decoder reports a valid duration. The limit is nonzero and uses 64-bit byte accounting even on x86. Individual decoding instances have separate budgets; the setting is not a global disk quota or a timeout for a noncooperative decoder.
- Reverse output preserves frame alignment, rate and channel layout. Seeking is based on the actual decoded frame count. Source metadata is preserved, except the forward PCM MD5 technical info is removed and a `reversed` technical field is added. Virtual tracks are read-only; the source file is not modified.
- For an initially unknown duration, the decoder reports the exact decoded duration (frames divided by sample rate) through `get_info()` after the cache is ready, and requests a playback-info update through the legacy dynamic-info and 2.25+ live-info interfaces. Neither path writes tags or scans the whole source during an info-only request. After EOF and successful cache preparation, a forced metadb hint also updates the static information for the exact virtual path and subsong (not the original track), using the actual decoded length and source file stats. The SDK hint list is prepared on the decoder thread and finalized asynchronously on the main thread; it owns its metadata and does not retain the decoder or PCM cache. Failed or cancelled preparation sends no hint; a failed metadata update is logged without invalidating playable PCM. The core's display/seekbar and Converter behavior still require Windows integration tests, and an entry may report unknown duration before decoding.
- Playback, metadata display, Converter integration and read-only virtual tracks have been tested inside foobar2000 2.26.5.

## Using the context menu

1. Select one or more local, network-share or supported HTTP/HTTPS file tracks in a foobar2000 playlist.
2. Open the context menu (keyboard: Shift+F10 or Context Menu key).
3. Open **Utilities > Reverse Player** and choose one of the following commands:
   - **Reverse**: sends the reversed entries to the destination selected in Preferences, activates it and selects and focuses the new entries.
   - **Reverse in place**: replaces selected rows of an editable, ordinary active playlist in place, independently of the destination preference. Unselected rows and the total item count remain unchanged, including duplicate tracks and noncontiguous selections. Selection and focus remain on their original positions. One undo point covers the entire replacement batch. Autoplaylists, locked playlists, library invocations, and any invocation whose active-playlist selection cannot be verified fall back to the dedicated playlist. A generic keyboard invocation must also identify its selection as coming from the active playlist.
4. Neither command starts playback automatically.
5. Play the entries normally, or use foobar2000's Converter to export reversed audio.

By default the selected track order is preserved. Duplicates and subsong IDs are always preserved. Applying the same command to an already reversed entry produces an entry for its original track, not a nested reverse decoder. A mixed selection toggles each selected track individually. Unsupported path types disable the command for the entire selection; the decoder validates the actual source and duration later. The source files are left untouched. Track information is requested asynchronously after inserting or replacing entries, without decoding audio at menu invocation.

### Play reverse (one-shot playback)

**Playback > Play reverse** plays an indicated track in reverse using foobar2000's native playback queue, without creating or changing any playlist or explicitly switching playlists. The source file and the original playlist entry stay unchanged. Play reverse does not use either playlist destination setting or the Reverse track order setting.

In the main Playback menu, the single selected track is used, or the focused selected row if multiple rows are selected. If nothing is selected, the focused row is used when available. There is also a keyboard-shortcut-only context command under Utilities > Reverse Player, available in the Context, Context / Playlist and Context / Now playing shortcut categories. For a multi-selection in a context that cannot identify the focused playlist row safely, the command refuses to choose a track arbitrarily. The ordinary Reverse and Reverse in place commands remain visible in the context menu; Play reverse is not shown there.

The command places the temporary virtual track at the front of the native playback queue and asks the core to start the next track immediately, even when playback is stopped or paused. Existing entries retain their original ordering, duplicates, subsong IDs and playlist-row associations. After the temporary track, foobar2000 continues its existing queue, or normal playback sequence when the queue is empty. The empty-queue and nonempty-queue behavior was verified inside foobar2000 2.26.5, including stopped, playing and paused states, duplicate queue entries, and continuation of ordinary playback.

The SDK has append/remove operations rather than atomic prepend. The component verifies each queue entry and copies it before removing its old occurrence; the original queue is never flushed. A nonempty queue needs space for both the temporary track and one rotation entry. If there is not enough room or an existing entry cannot be verified, the command refuses safely. If an SDK operation fails, the component attempts to restore the original queue; if it cannot verify restoration or detects an unexpected change, it stops and warns the user to check the queue.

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

## Regression test checklist

- Install the combined component package from a successful Build workflow in a test foobar2000 installation. Use the architecture normally installed.
- Select a short WAV or FLAC, invoke the context-menu command with the keyboard, check the new playlist and listen to the result. Verify the original playlist remains intact.
- Test seeking to start, middle and end; stop during preparation of a longer file; then play another track.
- Test a local file whose active source decoder actually reports zero duration (for example, raw AAC where supported). Reverse and Play reverse should complete, then seek within the decoded PCM; check the status bar/seekbar, Properties and Converter in actual foobar2000. Verify the resulting PCM against independent reversal. Test both RAM and disk cache paths, cancel preparation, retry after reducing the unknown-length cache limit to 1 MiB, verify the clear error and temp-file cleanup if it is exceeded, and then restore 8192 MiB. The same small total limit must not reject a known-length local file. Verify live network streams remain rejected. The portable tests exercise both native sample widths, exact-limit EOF, a missing EOF, I/O and allocation failures, cancellation, reinitialization and simulated 8 GiB offsets without using 8 GiB of disk.
- Test a selection with multiple tracks in both playlist-order settings, a track with a nonzero subsong ID if available, and applying the command a second time to restore original locations and order. Confirm that the setting is saved after restarting foobar2000. Verify migration from an older build with the checkbox enabled, keyboard/NVDA operation, Apply, Cancel, Reset, and both light and dark modes.
- Test both insertion modes, including repeated appends from different source playlists and from the dedicated playlist itself. Verify that only the newly appended items are selected, the first is focused, and previous items remain unchanged. Test renaming and reordering the dedicated playlist, restarting foobar2000, deleting the playlist, Undo/Redo, a pre-existing same-name playlist, and a locked or autoplaylist destination. Confirm that changing back to create-new mode retains the remembered dedicated destination for later use. Test the dedicated name field (native label, enabled in both modes, custom and Unicode names, blank/whitespace fallback, name collisions, Apply/Reset/Cancel, behavior after changing the name with an existing destination).
- Test in-place replacement on an ordinary playlist: noncontiguous selections, unselected duplicate tracks, subsong IDs, mixed reversed and normal entries, both track-order settings, repeated reversal, preserved focus and selection, Undo/Redo, and invoking while a track is playing. Verify fallback to the dedicated playlist from the media library, an autoplaylist or a locked playlist, including a same-handle selection in another context. Test both commands with their own keyboard shortcuts, including the previous Reverse shortcut after upgrading, and verify that Reverse in place is independent of the two radio settings. Test Apply/Reset/Cancel and retaining the chosen mode after restart.
- Test Play reverse with an empty playback queue, from stopped, playing and paused states. Verify the main Playback menu and all shortcut contexts, focused row in a multi-selection, playback of the original direction when returning to the same ordinary playlist item, seek/pause/stop, and unchanged playlist count, content and undo history. Confirm the temporary queue item is consumed and subsequent playback behaves normally. With a nonempty queue, verify immediate reverse playback, then unchanged queue order, playlist associations, duplicate entries and normal continuation; test stopped and paused playback, multiple playlists, and a queue with insufficient space.
- Convert a reversed 16- or 24-bit lossless test file without DSP, ReplayGain or dither and compare whole PCM frames to an independently reversed result. Test stereo channel order and a longer file that exceeds the RAM cache.
- Serve original synthetic WAV/FLAC/MP3 fixtures over a controlled HTTP server (and HTTPS where available). Test a regular response, redirect and signed query, no extension with valid MIME, incomplete body, missing/duplicate/oversized Content-Length, 206, chunked, ICY/HLS/PLS, cancellation and repeated playback/Converter. Count requests to confirm no body download for info-only reads and no additional requests while decoding/seeking; use a 1 MiB HTTP cap and a separate 1 MiB PCM cap to verify both limits independently, including a known-duration HTTP source. Compare reversed PCM bit-for-bit against a local file, test metadata/seekbar and confirm temp storage cleanup after success/cancel/failure. Verify actual exposed headers and final URL on foobar2000 2.0 and current x86/x64 builds. Do not mark the SDK integration as tested based on portable response/copy fixtures alone.
- Test a share such as `\\server\share\track.wav` and an equivalent mapped drive on Windows. Test SMB files with known and unknown durations, Unicode/long paths, single- and multi-subsong tracks, Reverse/Reverse in place/Play reverse/toggle back, seek, gapless playback and Converter. Compare the reversed PCM to the same file accessed locally. Disconnect the share before opening, during preparation and after the cache is ready; try replacing or truncating the source while preparing, cancelling, reconnecting and replaying. Confirm failures do not expose partial PCM or leak temporary PCM caches. Test share permission errors and missing files using the same account normally used by foobar2000. On older versions check how mapped drives are labeled by the SDK. No live SMB tests were performed in the portable environment.
- Verify that newly created virtual tracks can be saved and reopened, that source tags are not modified, and that actual temporary-file resources are released after stopping or completing decoding.

## Build

- foobar2000 SDK 2026-12-03 (downloaded from the official site, verified against the pinned SHA-256).
- Visual Studio 2022 / MSVC v143, C++20, Windows 10 SDK.
- Windows x86 (Win32) and x64.
- The build compiles and runs the standalone PCM, cache, virtual path, selection/subsong and decode lifecycle tests for both architectures before building the DLL.
- GitHub Actions first runs the portable core tests on Linux with AddressSanitizer, LeakSanitizer and UndefinedBehaviorSanitizer. The Build workflow requires these checks to pass; official release packages are built locally by the maintainer from a commit that passed CI. The Windows builds then run their native MSVC tests. This does not yet test the DLL inside foobar2000.
- Run the **Build** workflow from the Actions tab, or push a change to the repository. Pull requests also build.
- Download the `foo_reverser-component` artifact from a successful run. It contains a single `foo_reverser.fb2k-component` package for both architectures and its SHA-256. The package includes licensing notices and a source code reference.
- The local build script runs the Python packaging tests before creating the component package. The tests can also be run separately from the repository root with `python -m unittest discover -s tests -p test_package.py`. They validate the ZIP header layout, original timestamp encoding, archive contents, checksum and PE architecture checks.
- The Python packager captures metadata of existing files before reading their contents, including both DLLs and the third-party notices. It preserves the ordinary ZIP modification timestamp for compatibility and, where real creation time is available, the NTFS extra field (0x000A) with original modification, access and creation times in UTC FILETIME units (100 ns). Python 3.10/3.11 on Windows uses the creation-time semantics of st_ctime_ns; on newer versions st_birthtime_ns is preferred. A platform lacking a real creation timestamp retains the standard ZIP modification date without inventing a creation time or writing an incomplete NTFS timestamp tuple. Generated license.txt and SOURCE.txt use their actual packaging time. Restoring the extra timestamps after extraction depends on the extractor; no source timestamps are explicitly rewritten.

To build locally, install the Desktop development with C++ workload (including MSVC v143 and Windows SDK), 7-Zip, and Python 3.10 or later, then run from the repository root in Windows PowerShell:

    powershell -NoProfile -File scripts/build.ps1

The script writes binaries to `build/Win32/Release` and `build/x64/Release`, and the package to `dist/`.

## Releases

Official release packages are built and uploaded manually by the maintainer. Publishing a GitHub Release does not trigger a release build or upload assets. The Build workflow continues to run memory-safety checks and create test artifacts on pushes, pull requests and manual dispatch.

Before releasing, ensure the desired commit has passed CI and that the version in `src/component.cpp` matches the intended release tag. Build the matching source locally, using the instructions above or the maintainer's own configured environment. When both DLLs have been built in the standard output locations, create the versioned package, for example:

    python scripts/package.py --release-tag v1.1

This creates two files in `dist/`:

- `foo_reverser-1.1.fb2k-component`
- `foo_reverser-1.1.fb2k-component.sha256`

The package contains the same unversioned DLL names as the test build. The release tag determines the asset filenames, not the component version embedded in the DLL. Verify the SHA-256, then create the GitHub Release with the tag for the tested commit, include the changelog and upload both files manually. No workflow attaches or replaces official release assets.

## Future considerations

- Validate unknown-length local sources in actual foobar2000, including updated duration, seekbar and Converter integration, on both Windows architectures.
- Live internet radio is not a target for reverse playback.

## Licensing

The original Reverse Player code is licensed under GNU GPL version 3 only, with the foobar2000 linking exception in `LICENSE-EXCEPTION.txt`. The foobar2000 SDK and its included libraries retain their separate licenses, reproduced in `THIRD_PARTY_NOTICES.txt`. See `LICENSE` for the complete GPL text.

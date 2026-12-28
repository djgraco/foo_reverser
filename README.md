# Reverse Player (foo_reverser)

An independent foobar2000 component by DJ Graco for playing and converting audio in reverse.

**Development status:** the reverse PCM input decoder is implemented, including the hybrid RAM/disk cache, SDK file adapter and sample-accurate seeking in the reversed stream. The context menu and actual in-foobar2000 tests are still pending. This is not a user-ready release.

## Reverse decoding

- The decoder handles only the independent virtual scheme `reverser://`, followed by the hex-encoded canonical UTF-8 source path. The source subsong ID is retained separately by foobar2000.
- The initial implementation accepts finite-duration local drive-rooted files only. Network streams, unknown/infinite duration, UNC paths and changing PCM formats are not supported.
- The original decoder is selected through foobar2000's input manager. The source is decoded once from start to EOF (no looping, source seeking or DoP), using native PCM precision without extra resampling, gain adjustment or dither by Reverse Player. Source decoder options still apply.
- The cache defaults to 64 MiB per instance and spills into a temporary file through the SDK. It is local to the decoder instance and published only after successful full decoding. Startup latency and temporary disk usage therefore depend on the source length.
- Reverse output preserves frame alignment, rate and channel layout. Seeking is based on the actual decoded frame count. Source metadata is preserved, except the forward PCM MD5 technical info is removed and a `reversed` technical field is added. Virtual tracks are read-only; the source file is not modified.
- The context menu will be added next. This implementation has not yet been tested inside foobar2000, including virtual path handling, decoder compatibility and Converter integration.

## Build

- foobar2000 SDK 2026-12-03 (downloaded from the official site, verified against the pinned SHA-256).
- Visual Studio 2022 / MSVC v143, C++20, Windows 10 SDK.
- Windows x86 (Win32) and x64.
- The build compiles and runs the standalone PCM, cache, virtual path and decode lifecycle tests for both architectures before building the DLL.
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

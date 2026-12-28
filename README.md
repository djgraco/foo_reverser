# Reverse Player (foo_reverser)

An independent foobar2000 component by DJ Graco for playing and converting audio in reverse.

**Development status:** the standalone PCM frame reversal and hybrid RAM/disk cache cores and their tests are implemented. The cache defaults to 64 MiB of allocated PCM blocks per instance and now has an SDK adapter for lazy disk spill using the foobar2000 temporary-file service. The PCM chunk bridge preserves native SDK precision (float32 on x86, float64 on x64), sample rate and channel layout. The DLL still only registers the component name and version; the input decoder and context menu are not connected yet. The SDK adapter requires testing inside foobar2000.

## Build

- foobar2000 SDK 2026-12-03 (downloaded from the official site, verified against the pinned SHA-256).
- Visual Studio 2022 / MSVC v143, C++20, Windows 10 SDK.
- Windows x86 (Win32) and x64.
- The build compiles and runs the standalone PCM and cache tests for both architectures before building the DLL.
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
- Use the independent component ID `foo_reverser`; the planned virtual path scheme is `reverser://`.

The exact cache strategy and minimum supported foobar2000 version are not finalized. No license for our own source code has been selected yet. The downloaded SDK remains subject to its own licenses.

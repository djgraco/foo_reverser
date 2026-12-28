# Reverse Player (foo_reverser)

An independent foobar2000 component by DJ Graco for playing and converting audio in reverse.

**Development status:** build infrastructure only. The initial DLL registers the component's name and version; reverse decoding is not implemented yet.

## Build

- foobar2000 SDK 2026-12-03 (downloaded from the official site, verified against the pinned SHA-256).
- Visual Studio 2022 / MSVC v143, C++20, Windows 10 SDK.
- Windows x86 (Win32) and x64.
- Run the **Build** workflow from the Actions tab, or push a change to the repository. Pull requests also build.
- Download the `foo_reverser-component` artifact from a successful run. It contains a single `foo_reverser.fb2k-component` package for both architectures and its SHA-256.

To build locally, install the Desktop development with C++ workload (including MSVC v143 and Windows SDK), 7-Zip, and Python 3, then run from the repository root in Windows PowerShell:

    powershell -NoProfile -File scripts/build.ps1

The script writes binaries to `build/Win32/Release` and `build/x64/Release`, and the package to `dist/`.

GitHub Actions only creates test artifacts; releases are published manually.

## Development goals

- Use foobar2000's input decoders and preserve decoded PCM precision, sample rate, channel layout and frame alignment.
- Support reverse playback, seeking and conversion with bounded memory usage.
- Provide accessible keyboard and NVDA interaction.
- Use the independent component ID `foo_reverser`; the planned virtual path scheme is `reverser://`.

The exact cache strategy and minimum supported foobar2000 version are not finalized. No license for our own source code has been selected yet. The downloaded SDK remains subject to its own licenses.

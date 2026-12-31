#include <foobar2000/SDK/foobar2000-lite.h>
#include <foobar2000/SDK/componentversion.h>

DECLARE_COMPONENT_VERSION(
    "Reverse Player",
    "1.1",
    "Author: DJ Graco\n\n"
    "This component enables reverse playback and conversion of audio without modifying the original files. "
    "It allows you to create reversed playlists, reverse selected tracks in place, or instantly play a track in reverse while preserving the playlist and playback queue.\n\n"
    "Supports local audio files, including those with an unknown duration, files on network shares, and downloadable audio files over HTTP and HTTPS.\n\n"
    "https://github.com/djgraco/foo_reverser");

#ifdef _WIN32
VALIDATE_COMPONENT_FILENAME("foo_reverser.dll");
#endif

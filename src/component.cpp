#include <foobar2000/SDK/foobar2000-lite.h>
#include <foobar2000/SDK/componentversion.h>

DECLARE_COMPONENT_VERSION(
    "Reverse Player",
    "1.01",
    "Author: DJ Graco\n\n"
    "Play and convert audio in reverse without modifying the original files. "
    "Create reversed playlists, reverse tracks in place, or play a track in reverse instantly.\n\n"
    "https://github.com/djgraco/foo_reverser");

#ifdef _WIN32
VALIDATE_COMPONENT_FILENAME("foo_reverser.dll");
#endif

#pragma once

// macOS-only OS boundary, kept separate from the SDK and PCM engine so
// native CI can exercise actual filesystem handles and volume flags.
#ifdef __APPLE__
#include "network_file.h"
#include <sys/mount.h>
#include <sys/stat.h>

namespace foo_reverser::network_file {
inline bool macos_volume_is_network(const char* native) {
    struct stat info{};
    if (::stat(native, &info) != 0 || !S_ISREG(info.st_mode))
        throw source_error("Reverse Player requires an accessible regular file");
    struct statfs volume{};
    if (::statfs(native, &volume) != 0)
        throw source_error("Reverse Player could not determine the source filesystem");
    return (volume.f_flags & MNT_LOCAL) == 0;
}
}
#endif

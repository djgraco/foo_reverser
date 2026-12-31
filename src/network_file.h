#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>

namespace foo_reverser::network_file {

enum class access { local, share, unsupported_remote };

// Explicit UNC paths are filesystem resources even on SDK versions that
// mark them remote. For drive-rooted paths, only the distinct network-file
// attribute authorizes network access; do not infer it from remote alone.
constexpr access classify(bool unc, bool remote, bool network) noexcept {
    if (unc) return access::share;
    if (remote) return access::unsupported_remote;
    return network ? access::share : access::local;
}

// An actual mounted remote filesystem is not a streaming URI. SDK
// attrs can be absent (or false) on Unix; mount flags are authoritative.
constexpr access classify_macos(bool mounted_network, bool remote, bool network) noexcept {
    if (mounted_network || network) return access::share;
    return remote ? access::unsupported_remote : access::local;
}

struct identity {
    std::optional<std::uint64_t> size;
    std::optional<std::uint64_t> modified;
};

class source_error final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

inline void require_file(const identity& info, bool seekable) {
    if (!info.size || *info.size == 0 || !seekable)
        throw source_error("Reverse Player requires a nonempty, seekable network file of known size");
}

// The filesystem and open handle need not expose exactly the same timestamp
// support; compare the values that are available from both.
inline void check_consistent(const identity& a, const identity& b) {
    if (!a.size || !b.size || *a.size != *b.size ||
        (a.modified && b.modified && a.modified != b.modified))
        throw source_error("Reverse Player: network file changed during preparation");
}

// A previously observed stamp must still be available; don't silently accept
// disappearance of a size or timestamp after the original observation.
inline void check_unchanged(const identity& before, const identity& after) {
    check_consistent(before, after);
    if (before.modified && !after.modified)
        throw source_error("Reverse Player: network file modification time became unavailable");
}

} // namespace foo_reverser::network_file

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace foo_reverser {

// Persist numerical values; new modes must not change existing values.
enum class playlist_destination_mode : std::int64_t {
    create_new = 0,
    append_dedicated = 1,
};

inline constexpr auto default_playlist_destination_mode = playlist_destination_mode::create_new;
inline constexpr char default_dedicated_playlist_name[] = "Reversed";

// Keep the user's UTF-8 name unchanged, except an empty or whitespace-only
// value uses the default rather than requesting an unnamed playlist.
inline std::string normalize_dedicated_playlist_name(std::string_view value) {
    return value.find_first_not_of(" \t\r\n") == std::string_view::npos
        ? std::string(default_dedicated_playlist_name) : std::string(value);
}

// Invalid/unknown values use the original, non-modifying playlist behavior.
inline constexpr playlist_destination_mode playlist_destination_mode_from_config(std::int64_t value) noexcept {
    return value == static_cast<std::int64_t>(playlist_destination_mode::append_dedicated)
        ? playlist_destination_mode::append_dedicated : default_playlist_destination_mode;
}

// Read applied settings when processing a context-menu invocation.
bool get_reverse_playlist_order();
playlist_destination_mode get_playlist_destination_mode();
std::string get_dedicated_playlist_name();

} // namespace foo_reverser

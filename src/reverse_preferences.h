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
inline constexpr char default_new_playlist_name[] = "Reversed";
inline constexpr char default_dedicated_playlist_name[] = "Reversed";

// Keep the user's UTF-8 name unchanged, except an empty or whitespace-only
// value uses that destination's default rather than an unnamed playlist.
inline std::string normalize_playlist_name(std::string_view value, std::string_view fallback) {
    return value.find_first_not_of(" \t\r\n") == std::string_view::npos
        ? std::string(fallback) : std::string(value);
}

inline std::string normalize_new_playlist_name(std::string_view value) {
    return normalize_playlist_name(value, default_new_playlist_name);
}

inline std::string normalize_dedicated_playlist_name(std::string_view value) {
    return normalize_playlist_name(value, default_dedicated_playlist_name);
}

// The two names are independent. Changing a preference never renames or
// re-identifies an existing dedicated playlist (which is remembered by GUID).
struct playlist_name_settings {
    std::string new_playlist = default_new_playlist_name;
    std::string dedicated_playlist = default_dedicated_playlist_name;

    bool operator==(const playlist_name_settings&) const = default;

    void normalize() {
        new_playlist = normalize_new_playlist_name(new_playlist);
        dedicated_playlist = normalize_dedicated_playlist_name(dedicated_playlist);
    }

    const std::string& for_destination(playlist_destination_mode mode) const noexcept {
        return mode == playlist_destination_mode::append_dedicated ? dedicated_playlist : new_playlist;
    }
};

// Invalid/unknown values use the original, non-modifying playlist behavior.
inline constexpr playlist_destination_mode playlist_destination_mode_from_config(std::int64_t value) noexcept {
    return value == static_cast<std::int64_t>(playlist_destination_mode::append_dedicated)
        ? playlist_destination_mode::append_dedicated : default_playlist_destination_mode;
}

// Read applied settings when processing a context-menu invocation.
bool get_reverse_playlist_order();
playlist_destination_mode get_playlist_destination_mode();
playlist_name_settings get_playlist_names();

// Both native preference UIs use the same persistent configStore keys.
void set_reverse_playlist_order(bool value);
void set_playlist_destination_mode(playlist_destination_mode value);
void set_new_playlist_name(const std::string& value);
void set_dedicated_playlist_name(const std::string& value);

} // namespace foo_reverser

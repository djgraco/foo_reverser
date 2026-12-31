#pragma once

#include "http_source.h"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace foo_reverser {

inline constexpr std::string_view reverse_scheme = "reverser://";
inline constexpr std::string_view local_file_scheme = "file://";

// The canonical path belongs to the platform that will open it. Keep the
// portable Windows fixtures explicit and never reinterpret a foreign path.
enum class path_style { windows, macos };
#if defined(__APPLE__)
inline constexpr auto native_path_style = path_style::macos;
#else
inline constexpr auto native_path_style = path_style::windows;
#endif

inline bool is_reverse_path(std::string_view path) noexcept {
    return path.starts_with(reverse_scheme);
}

// Initially accept canonical drive-rooted Windows file paths, including the
// extended-length drive form. UNC is classified separately; virtual schemes, relative
// paths and nested reverser paths are deliberately excluded.
inline bool is_local_source_path(std::string_view path) noexcept {
    if (!path.starts_with(local_file_scheme) ||
        path.find('\0') != std::string_view::npos) {
        return false;
    }
    auto name = path.substr(local_file_scheme.size());
    if (name.starts_with(R"(\\?\)")) {
        name.remove_prefix(4);
    }
    if (name.size() <= 3) {
        return false;
    }
    const auto drive = name[0];
    const bool is_letter = (drive >= 'a' && drive <= 'z') ||
                           (drive >= 'A' && drive <= 'Z');
    return is_letter && name[1] == ':' &&
           (name[2] == '\\' || name[2] == '/');
}

// UNC is a Windows filesystem path, not an Internet media URI. Accept
// ordinary and extended-length server/share/file forms; reject roots,
// devices, named pipes, empty/dot components and alternate data streams.
inline bool is_unc_source_path(std::string_view path) noexcept {
    if (!path.starts_with(local_file_scheme)) return false;
    auto name = path.substr(local_file_scheme.size());
    const auto separator = [](char c) { return c == '\\' || c == '/'; };
    if (name.starts_with(R"(\\?\)")) {
        name.remove_prefix(4);
        if (!http::starts_ci(name, "UNC\\")) return false;
        name.remove_prefix(4);
    } else {
        if (name.size() < 2 || !separator(name[0]) || !separator(name[1])) return false;
        name.remove_prefix(2);
    }
    unsigned component = 0;
    for (;;) {
        const auto end = name.find_first_of("\\/");
        const auto part = name.substr(0, end);
        if (part.empty() || part == "." || part == ".." ||
            part.find_first_of(":<>\"|?*") != std::string_view::npos) return false;
        for (unsigned char c : part) if (c < 32 || c == 127) return false;
        if (component < 2 && (part.back() == '.' || part.back() == ' ')) return false;
        if (component == 0 && part.find('@') != std::string_view::npos) return false;
        if (component == 1 && (http::equals_ci(part, "IPC$") ||
            http::equals_ci(part, "pipe") || http::equals_ci(part, "mailslot"))) return false;
        if (component < 3) ++component;
        if (end == std::string_view::npos) return component >= 3;
        name.remove_prefix(end + 1);
    }
}

inline bool is_windows_file_source(std::string_view path) noexcept {
    return is_local_source_path(path) || is_unc_source_path(path);
}

// SDK filesystem.cpp compactHomeDir()/expandHomeDir() use file://~/...
// as well as file:///absolute/path. The payload is a native filename, NOT
// a percent-encoded RFC file URI. No I/O takes place during menu validation.
inline bool is_macos_file_source(std::string_view path) noexcept {
    if (!path.starts_with(local_file_scheme) ||
        path.find('\0') != std::string_view::npos) return false;
    auto name = path.substr(local_file_scheme.size());
    if (name.starts_with("~/")) name.remove_prefix(1);
    if (!name.starts_with('/') || name.starts_with("//") ||
        name.size() <= 1 || name.ends_with('/')) return false;
    // Reject dot components and ambiguous empty segments, including roots.
    name.remove_prefix(1);
    while (!name.empty()) {
        const auto end = name.find('/');
        const auto part = name.substr(0, end);
        if (part.empty() || part == "." || part == "..") return false;
        if (end == std::string_view::npos) return true;
        name.remove_prefix(end + 1);
    }
    return false;
}

inline bool is_file_source(std::string_view path, path_style style) noexcept {
    return style == path_style::macos ? is_macos_file_source(path) : is_windows_file_source(path);
}

// Hex-encode the exact UTF-8 bytes of the canonical source path. The virtual
// URL has no source extension, nested separators, spaces or ambiguous escapes.
// Subsong IDs are carried separately by foobar2000's playable_location.
inline std::string make_reverse_path(std::string_view source, path_style style = path_style::windows) {
    if (!is_file_source(source, style) && !http::is_file_url(source)) {
        throw std::invalid_argument("Reverse Player requires a local or network file, or HTTP/HTTPS file URL");
    }

    constexpr std::string_view digits = "0123456789abcdef";
    std::string result{reverse_scheme};
    if (source.size() > (result.max_size() - result.size()) / 2) {
        throw std::length_error("Reverse Player path is too long");
    }
    result.reserve(result.size() + source.size() * 2);
    for (char c : source) {
        const auto byte = static_cast<unsigned char>(c);
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 15u]);
    }
    return result;
}

inline int hex_value(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

inline std::string get_source_path(std::string_view path, path_style style = path_style::windows) {
    if (!is_reverse_path(path)) {
        throw std::invalid_argument("Invalid Reverse Player path");
    }
    const auto encoded = path.substr(reverse_scheme.size());
    if (encoded.empty() || encoded.size() % 2 != 0) {
        throw std::invalid_argument("Invalid Reverse Player path");
    }
    std::string source;
    source.reserve(encoded.size() / 2);
    for (std::size_t i = 0; i < encoded.size(); i += 2) {
        const auto high = hex_value(encoded[i]);
        const auto low = hex_value(encoded[i + 1]);
        if (high < 0 || low < 0) {
            throw std::invalid_argument("Invalid Reverse Player path");
        }
        source.push_back(static_cast<char>(static_cast<unsigned char>((high << 4) | low)));
    }
    if (!is_file_source(source, style) && !http::is_file_url(source)) {
        throw std::invalid_argument("Reverse Player requires a local or network file, or HTTP/HTTPS file URL");
    }
    return source;
}

// source is the decoded canonical UTF-8 path, not the virtual hex URL.
// Windows accepts both separator forms; on macOS a backslash is literal. Keep the
// original filename bytes, including spaces and non-ASCII characters.
inline std::string_view source_filename(std::string_view source, path_style style = path_style::windows) noexcept {
    if (http::is_source(source)) {
        const auto name = http::filename(source);
        return name.empty() ? std::string_view("HTTP audio") : name;
    }
    const auto separator = style == path_style::macos ? source.find_last_of('/') : source.find_last_of("\\/");
    return separator == std::string_view::npos ? source : source.substr(separator + 1);
}

// Use the filename only when the source has no non-empty TITLE value.
// Works with the SDK's file_info and the portable test metadata fixture.
// Existing (including multiple) title values and all other tags are kept.
template <typename Info>
void ensure_source_title(Info& info, std::string_view source, path_style style = path_style::windows) {
    const auto count = info.meta_get_count_by_name("TITLE");
    for (std::size_t i = 0; i < count; ++i) {
        const auto* value = info.meta_get("TITLE", i);
        if (value && *value) return;
    }
    const auto name = source_filename(source, style);
    if (!name.empty()) {
        info.meta_set_ex("TITLE", 5, name.data(), name.size());
    }
}

// A track location comprises both the path and the foobar2000 subsong ID.
// Applying Reverse Player twice returns the original location, with no
// nested reverse decoder. This also handles a mixed selection consistently.
struct reverse_location {
    std::string path;
    std::uint32_t subsong;
};

inline reverse_location toggle_reverse_location(std::string_view path, std::uint32_t subsong,
                                               path_style style = path_style::windows) {
    const bool reversed = is_reverse_path(path);
    auto source = reversed ? get_source_path(path, style) : std::string(path);
    if (http::is_source(source) && subsong != 0)
        throw std::invalid_argument("Reverse Player supports only single-subsong HTTP files");
    return {reversed ? std::move(source) : make_reverse_path(source, style), subsong};
}

// For quick menu availability checks only; exact URL validation is performed
// by toggle_reverse_location() before any playlist is created.
inline bool can_toggle_location(std::string_view path, std::uint32_t subsong = 0,
                                path_style style = path_style::windows) noexcept {
    return is_file_source(path, style) || (subsong == 0 && http::is_file_url(path)) || is_reverse_path(path);
}

// The configured order only changes the mapping from destination index to
// selected track index. It does not change direction or PCM within a track.
inline constexpr bool default_reverse_playlist_order = false;

inline std::size_t playlist_source_index(std::size_t index, std::size_t count,
                                         bool reverse_order) {
    if (index >= count) {
        throw std::out_of_range("Reverse Player selection index out of range");
    }
    return reverse_order ? count - 1 - index : index;
}

} // namespace foo_reverser

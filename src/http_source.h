#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace foo_reverser::http {

inline constexpr std::int64_t default_download_mib = 2048;
inline constexpr std::int64_t min_download_mib = 1;
inline constexpr std::int64_t max_download_mib = 65536;

constexpr std::uint64_t download_limit_bytes(std::int64_t mib) noexcept {
    return static_cast<std::uint64_t>(std::clamp(mib, min_download_mib, max_download_mib))
        * 1024u * 1024u;
}

inline char lower(char c) noexcept {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
}

inline bool equals_ci(std::string_view a, std::string_view b) noexcept {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
        [](char x, char y) { return lower(x) == lower(y); });
}

inline bool starts_ci(std::string_view s, std::string_view p) noexcept {
    return s.size() >= p.size() && equals_ci(s.substr(0, p.size()), p);
}

inline bool is_https(std::string_view path) noexcept { return starts_ci(path, "https://"); }

inline std::string_view authority(std::string_view path) noexcept {
    const auto offset = is_https(path) ? 8u : 7u;
    if (path.size() < offset) return {};
    auto rest = path.substr(offset);
    return rest.substr(0, rest.find_first_of("/?#"));
}

// This is an allow-list, not a URL canonicalizer. Preserve the exact URL
// (including escaped path and query); reject ambiguous authority syntax.
inline bool is_source(std::string_view url) noexcept {
    if (!is_https(url) && !starts_ci(url, "http://")) return false;
    for (unsigned char c : url) {
        if (c <= 32 || c == 127 || c == '\\') return false;
    }
    auto host = authority(url);
    if (host.empty() || host.find_first_of("@%") != std::string_view::npos) return false;
    auto valid_port = [](std::string_view s) {
        unsigned n = 0;
        if (s.empty() || s.size() > 5) return false;
        for (char c : s) {
            if (c < '0' || c > '9') return false;
            n = n * 10u + static_cast<unsigned>(c - '0');
        }
        return n > 0 && n <= 65535;
    };
    if (host.front() == '[') {
        const auto close = host.find(']');
        if (close == std::string_view::npos || close <= 1) return false;
        const auto address = host.substr(1, close - 1);
        if (address.find(':') == std::string_view::npos) return false;
        for (char c : address) {
            if (!((c >= '0' && c <= '9') || (lower(c) >= 'a' && lower(c) <= 'f') ||
                  c == ':' || c == '.')) return false;
        }
        const auto suffix = host.substr(close + 1);
        return suffix.empty() || (suffix.front() == ':' && valid_port(suffix.substr(1)));
    }
    const auto colon = host.find(':');
    if (colon != std::string_view::npos && !valid_port(host.substr(colon + 1))) return false;
    host = host.substr(0, colon);
    if (host.empty()) return false;
    for (char c : host) {
        if (!((lower(c) >= 'a' && lower(c) <= 'z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '.')) return false;
    }
    return true;
}

inline std::string_view filename(std::string_view url) noexcept {
    if (!is_source(url)) return {};
    const auto offset = (is_https(url) ? 8u : 7u) + authority(url).size();
    auto path = url.substr(offset);
    path = path.substr(0, path.find_first_of("?#"));
    const auto slash = path.find_last_of('/');
    return slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
}

inline std::string extension(std::string_view url) {
    auto name = filename(url);
    const auto dot = name.find_last_of('.');
    if (dot == std::string_view::npos) return {};
    name.remove_prefix(dot + 1);
    if (name.empty() || name.size() > 16) return {};
    std::string result;
    for (char c : name) {
        if (!((lower(c) >= 'a' && lower(c) <= 'z') || (c >= '0' && c <= '9'))) return {};
        result.push_back(lower(c));
    }
    return result;
}

inline std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

inline std::string_view mime_type(std::string_view value) noexcept {
    return trim(value.substr(0, value.find(';')));
}

// MIME fallback for extensionless URLs or redirects from generic endpoints.
inline std::string decoder_extension(std::string_view final_url, std::string_view original,
                                     std::string_view mime) {
    auto ext = extension(final_url);
    if (ext.empty()) ext = extension(original);
    if (!ext.empty()) return ext;
    mime = mime_type(mime);
    if (equals_ci(mime, "audio/flac") || equals_ci(mime, "audio/x-flac")) return "flac";
    if (equals_ci(mime, "audio/mpeg")) return "mp3";
    if (equals_ci(mime, "audio/wav") || equals_ci(mime, "audio/x-wav") ||
        equals_ci(mime, "audio/wave")) return "wav";
    if (equals_ci(mime, "audio/mp4")) return "m4a";
    if (equals_ci(mime, "audio/aac") || equals_ci(mime, "audio/aacp")) return "aac";
    if (equals_ci(mime, "audio/ogg") || equals_ci(mime, "application/ogg")) return "ogg";
    if (equals_ci(mime, "audio/opus")) return "opus";
    if (equals_ci(mime, "audio/x-ms-wma")) return "wma";
    return {};
}

inline bool playlist_path(std::string_view url) noexcept {
    const auto name = filename(url);
    const auto dot = name.find_last_of('.');
    if (dot == std::string_view::npos) return false;
    const auto ext = name.substr(dot + 1);
    for (const auto blocked : {"m3u", "m3u8", "pls", "mpd", "xspf", "asx", "wax", "wvx",
                               "smil", "url", "cue"})
        if (equals_ci(ext, blocked)) return true;
    return false;
}

inline bool is_file_url(std::string_view url) noexcept {
    return is_source(url) && !playlist_path(url);
}

inline bool unsupported_mime(std::string_view s) noexcept {
    s = mime_type(s);
    return starts_ci(s, "text/") || equals_ci(s, "audio/mpegurl") ||
           equals_ci(s, "audio/x-mpegurl") || equals_ci(s, "audio/x-scpls") ||
           equals_ci(s, "application/mpegurl") || equals_ci(s, "application/x-mpegurl") ||
           equals_ci(s, "application/vnd.apple.mpegurl") || equals_ci(s, "application/dash+xml") ||
           equals_ci(s, "application/xspf+xml") || equals_ci(s, "application/smil+xml") ||
           equals_ci(s, "application/pls+xml") || equals_ci(s, "application/json") ||
           equals_ci(s, "application/xml");
}

class source_error final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

inline std::uint64_t parse_length(std::string_view s) {
    s = trim(s);
    std::uint64_t n = 0;
    for (char c : s) {
        if (c < '0' || c > '9' || n > ((std::numeric_limits<std::uint64_t>::max)() -
                static_cast<unsigned>(c - '0')) / 10u)
            throw source_error("Reverse Player: invalid HTTP Content-Length");
        n = n * 10u + static_cast<unsigned>(c - '0');
    }
    if (!n) throw source_error("Reverse Player: HTTP source has no positive Content-Length");
    return n;
}

struct response {
    std::string final_url, status, content_length, content_type, content_encoding;
    bool transfer_encoding = false, content_range = false, icy = false;
    std::optional<std::uint64_t> sdk_size;
};

inline std::uint64_t validate_response(std::string_view original, const response& r,
                                       std::uint64_t limit) {
    if (!is_source(original) || !is_source(r.final_url) || (is_https(original) && !is_https(r.final_url)))
        throw source_error("Reverse Player: unsupported HTTP redirect destination");
    if (r.status != "200" && !r.status.starts_with("200 "))
        throw source_error("Reverse Player: HTTP source requires a complete 200 response");
    if (r.transfer_encoding || r.content_range ||
        (!r.content_encoding.empty() && !equals_ci(trim(r.content_encoding), "identity")))
        throw source_error("Reverse Player: chunked, partial or encoded HTTP responses are unsupported");
    if (r.icy || playlist_path(original) || playlist_path(r.final_url) || unsupported_mime(r.content_type))
        throw source_error("Reverse Player: live HTTP streams and playlists are unsupported");
    if (r.content_type.find_first_of("\r\n") != std::string::npos)
        throw source_error("Reverse Player: ambiguous HTTP Content-Type");
    const auto length = parse_length(r.content_length);
    if (r.sdk_size && *r.sdk_size != length)
        throw source_error("Reverse Player: inconsistent HTTP source size");
    if (length > limit)
        throw source_error("Reverse Player: maximum HTTP download size exceeded "
                           "(see Preferences > Advanced > Tools > Reverse Player)");
    return length;
}

// Copy exactly the validated number of bytes, without storing the body in RAM.
// The caller owns an unpublished temporary snapshot and discards it on error.
template <typename Read, typename Write, typename Abort>
void download_exact(std::uint64_t expected, Read&& read, Write&& write, Abort& abort) {
    if (!expected) throw source_error("Reverse Player: empty HTTP source");
    std::array<std::byte, 65536> buffer;
    auto left = expected;
    while (left) {
        abort.check();
        const auto wanted = static_cast<std::size_t>((std::min)(left,
            static_cast<std::uint64_t>(buffer.size())));
        const auto n = read(buffer.data(), wanted);
        if (n == 0) throw source_error("Reverse Player: incomplete HTTP download");
        if (n > wanted) throw source_error("Reverse Player: invalid HTTP read size");
        abort.check();
        write(buffer.data(), n);
        left -= n;
    }
    abort.check();
    if (read(buffer.data(), 1) != 0)
        throw source_error("Reverse Player: HTTP body exceeds Content-Length");
    abort.check();
}

} // namespace foo_reverser::http

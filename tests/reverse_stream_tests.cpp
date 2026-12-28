#include "../src/reverse_path.h"
#include "../src/reverse_preferences.h"
#include "../src/reverse_stream.h"
#include "../src/pcm_cache.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace foo_reverser;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename Exception, typename F>
void expect_throw(F&& f, const char* message) {
    bool thrown = false;
    try {
        f();
    } catch (const Exception&) {
        thrown = true;
    }
    require(thrown, message);
}

void test_playlist_destination_preferences() {
    require(std::string_view(default_dedicated_playlist_name) == "Reversed", "Wrong default dedicated playlist name");
    require(normalize_dedicated_playlist_name("") == "Reversed", "Empty playlist name must use default");
    require(normalize_dedicated_playlist_name(" \t\r\n") == "Reversed", "Whitespace-only name must use default");
    require(normalize_dedicated_playlist_name("Reverse Mixes (2026)") == "Reverse Mixes (2026)",
            "Custom playlist name changed");
    const std::string utf8_name = "Nagrania odwr\xc3\xb3" "cone";
    require(normalize_dedicated_playlist_name(utf8_name) == utf8_name, "UTF-8 playlist name changed");
    require(normalize_dedicated_playlist_name(" Reversed ") == " Reversed ", "Non-empty name must be preserved");
    require(default_playlist_destination_mode == playlist_destination_mode::create_new,
            "The default destination must preserve the existing behavior");
    require(playlist_destination_mode_from_config(0) == playlist_destination_mode::create_new,
            "Create-new setting changed");
    require(playlist_destination_mode_from_config(1) == playlist_destination_mode::append_dedicated,
            "Append setting changed");
    for (const auto invalid : {std::int64_t{-1}, std::int64_t{2}, std::numeric_limits<std::int64_t>::max()}) {
        require(playlist_destination_mode_from_config(invalid) == playlist_destination_mode::create_new,
                "Unknown destination mode must fall back to create-new");
    }
}

void test_paths() {
    const std::array<std::string, 5> sources{
        R"(file://C:\Music\Track.flac)",
        R"(file://d:\A & B\track #1%2.mp3)",
        "file://E:/Music/Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87.wav",
        R"(file://\\?\F:\Long Folder\recording.wav)",
        "file://g:\\" + std::string(320, 'a') + ".wav",
    };
    constexpr std::string_view hex_digits = "0123456789abcdef";
    for (const auto& source : sources) {
        const auto uri = make_reverse_path(source);
        require(is_reverse_path(uri), "Generated URL lacks our scheme");
        require(!is_reverse_path(source), "Ordinary file path claimed by reverser");
        for (const char digit : std::string_view(uri).substr(reverse_scheme.size())) {
            require(hex_digits.find(digit) != std::string_view::npos, "Non-hex character in URL");
        }
        require(get_source_path(uri) == source, "Source path changed during round trip");
        auto upper = uri;
        for (auto i = reverse_scheme.size(); i < upper.size(); ++i) {
            if (upper[i] >= 'a' && upper[i] <= 'f') {
                upper[i] = static_cast<char>(upper[i] - 'a' + 'A');
            }
        }
        require(get_source_path(upper) == source, "Uppercase hex was rejected");
    }
    require(make_reverse_path("file://C:/a") == "reverser://66696c653a2f2f433a2f61",
            "Incorrect canonical URL encoding");
    const std::array<std::string, 10> bad_sources{
        "", "C:\\foo.wav", "file://C:track.wav", "file://C:\\",
        "file://", R"(file://\\server\share\track.wav)",
        R"(file://\\?\UNC\server\share\track.wav)", "https://example.test/track.wav",
        make_reverse_path(sources[0]), std::string("file://C:/abc\0def", 17)
    };
    for (const auto& source : bad_sources) {
        expect_throw<std::invalid_argument>([&] { (void)make_reverse_path(source); },
                                            "Invalid source path was accepted");
    }

    // Encode invalid payloads independently to exercise the parser, not just
    // the URL builder. Reverser paths must never recurse or open a remote URL.
    for (const auto& source : bad_sources) {
        std::string encoded{reverse_scheme};
        for (const unsigned char c : source) {
            encoded += hex_digits[c >> 4];
            encoded += hex_digits[c & 15u];
        }
        expect_throw<std::invalid_argument>([&] { (void)get_source_path(encoded); },
                                            "Invalid encoded source path was accepted");
    }

    for (const auto bad : {"reverse://00", "reverser://", "reverser://0",
                           "reverser://gg", "reverser://66%20"}) {
        expect_throw<std::invalid_argument>([&] { (void)get_source_path(bad); },
                                            "Malformed URL was accepted");
    }
}

// Match the subset of file_info's API used by ensure_source_title(). Keeping
// this fixture SDK-independent makes the same tests run under MSVC and ASan.
struct test_metadata {
    std::map<std::string, std::vector<std::string>, std::less<>> tags;
    unsigned set_calls = 0;

    std::size_t meta_get_count_by_name(const char* name) const {
        const auto it = tags.find(name);
        return it == tags.end() ? 0 : it->second.size();
    }
    const char* meta_get(const char* name, std::size_t index) const {
        const auto it = tags.find(name);
        if (it == tags.end() || index >= it->second.size()) return nullptr;
        return it->second[index].c_str();
    }
    void meta_set_ex(const char* name, std::size_t name_size,
                     const char* value, std::size_t value_size) {
        ++set_calls;
        tags[std::string(name, name_size)] = {std::string(value, value_size)};
    }
};

void test_source_title() {
    const std::array<std::pair<std::string, std::string>, 6> cases{{
        {R"(file://C:\Music\Track.flac)", "Track.flac"},
        {R"(file://d:\A & B\track #1%2.mp3)", "track #1%2.mp3"},
        {"file://E:/Music/Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87.wav",
         "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87.wav"},
        {R"(file://\\?\F:\Long Folder\recording.wav)", "recording.wav"},
        {"file://G:/recording", "recording"},
        {"file://H:/folder/part.2.m4a", "part.2.m4a"},
    }};
    for (const auto& [source, expected] : cases) {
        const auto decoded = get_source_path(make_reverse_path(source));
        require(source_filename(decoded) == expected, "Incorrect original filename");
        for (const bool empty_title : {false, true}) {
            test_metadata info;
            info.tags = {{"ARTIST", {"Artist A", "Artist B"}}, {"COMMENT", {"test"}},
                         {"CUSTOM TAG", {"value"}}};
            if (empty_title) info.tags["TITLE"] = {"", ""};
            auto expected_tags = info.tags;
            expected_tags["TITLE"] = {expected};
            ensure_source_title(info, decoded);
            require(info.tags == expected_tags && info.set_calls == 1,
                    "Missing title fallback changed other metadata or filename");
            ensure_source_title(info, decoded);
            require(info.tags == expected_tags && info.set_calls == 1,
                    "Repeated title lookup changed metadata");
        }
        for (const std::vector<std::string>& titles : {
                 std::vector<std::string>{"Original"},
                 std::vector<std::string>{"First", "Second"},
                 std::vector<std::string>{"", "Second"}}) {
            test_metadata info;
            info.tags = {{"TITLE", titles}, {"ARTIST", {"Artist"}}};
            const auto before = info.tags;
            ensure_source_title(info, decoded);
            require(info.tags == before && info.set_calls == 0,
                    "Existing title values were modified");
        }
    }
}

void test_toggle_locations() {
    const std::string first = R"(file://C:\Music\album.flac)";
    const std::string second = R"(file://D:\Music\single.mp3)";
    const auto reversed_second = make_reverse_path(second);
    // Mixed selection with distinct subsong IDs and a duplicate location.
    const std::array<reverse_location, 4> selected{{
        {first, 7}, {reversed_second, 0}, {first, 18}, {first, 7}
    }};
    const std::array<std::string, 4> expected{{
        make_reverse_path(first), second, make_reverse_path(first), make_reverse_path(first)
    }};
    require(!default_reverse_playlist_order, "Default order is not preserved");
    for (const bool reverse_order : {false, true}) {
        std::vector<reverse_location> result;
        for (std::size_t i = 0; i < selected.size(); ++i) {
            const auto& track = selected[playlist_source_index(i, selected.size(), reverse_order)];
            require(can_toggle_location(track.path), "Supported location disabled");
            result.push_back(toggle_reverse_location(track.path, track.subsong));
        }
        require(result.size() == selected.size(), "Selection lost an entry");
        for (std::size_t i = 0; i < result.size(); ++i) {
            const auto original_index = reverse_order ? selected.size() - 1 - i : i;
            require(result[i].path == expected[original_index], "Selection order or direction changed");
            require(result[i].subsong == selected[original_index].subsong, "Subsong ID changed");
        }

        // Re-running with the same setting restores the original locations
        // AND their original order, for either preference value.
        for (std::size_t i = 0; i < result.size(); ++i) {
            const auto& track = result[playlist_source_index(i, result.size(), reverse_order)];
            const auto restored = toggle_reverse_location(track.path, track.subsong);
            require(restored.path == selected[i].path && restored.subsong == selected[i].subsong,
                    "Double reversal did not restore original selection location and order");
        }
        require(playlist_source_index(0, 1, reverse_order) == 0, "Single-track order changed");
        expect_throw<std::out_of_range>([&] { (void)playlist_source_index(0, 0, reverse_order); },
                                        "Empty selection indexing accepted");
        expect_throw<std::out_of_range>([&] { (void)playlist_source_index(4, 4, reverse_order); },
                                        "Invalid selection index accepted");
    }

    constexpr std::string_view network = "https://example.test/stream";
    require(!can_toggle_location(network), "Unsupported network source enabled");
    expect_throw<std::invalid_argument>([&] { (void)toggle_reverse_location(network, 0); },
                                       "Unsupported selection entry accepted");
    expect_throw<std::invalid_argument>([] { (void)toggle_reverse_location("reverser://zz", 1); },
                                       "Malformed reverse path accepted");
}

void test_seek() {
    require(seek_frame(0.0, 48000, 48000) == 0, "Seek to zero");
    require(seek_frame(-1.0, 48000, 48000) == 0, "Negative seek");
    require(seek_frame(0.5, 48000, 48000) == 24000, "Half-second seek");
    require(seek_frame(0.125, 4, 20) == 1, "Half-frame rounding");
    require(seek_frame(1.0, 48000, 48000) == 48000, "Seek to EOF");
    require(seek_frame(2.0, 48000, 48000) == 48000, "Seek beyond EOF");
    require(seek_frame(1.0e300, 48000, 48000) == 48000, "Overflowing time seek");
    const auto biggest = (std::numeric_limits<std::uint64_t>::max)();
    require(seek_frame(1.0e300, 48000, biggest) == biggest, "Large frame count seek");
    require(seek_frame(1.0, 48000, 0) == 0, "Empty stream seek");
    require(seek_frame(1.0e12, 48000, biggest) == 48000000000000000ull,
            "64-bit seek truncated");
    expect_throw<reverse_stream_error>([] {
        (void)seek_frame((std::numeric_limits<double>::quiet_NaN)(), 48000, 100);
    }, "NaN seek accepted");
    expect_throw<reverse_stream_error>([] {
        (void)seek_frame((std::numeric_limits<double>::infinity)(), 48000, 100);
    }, "Infinite seek accepted");
    expect_throw<reverse_stream_error>([] { (void)seek_frame(1.0, 0, 100); },
                                      "Invalid sample rate accepted");
}

struct aborted : std::runtime_error { aborted() : std::runtime_error("Cancelled") {} };
struct test_abort {
    bool cancelled = false;
    void check() const { if (cancelled) throw aborted(); }
};

struct test_chunk {
    pcm::pcm_format spec{48000, 2, 3};
    std::vector<float> samples;
    std::size_t frames = 0;
    void set_sample_count(std::size_t value) { frames = value; }
    std::size_t get_sample_count() const { return frames; }
};

// Reuse the real portable PCM cache; only the SDK audio_chunk and
// source decoder are simulated. No actual foobar2000 process is involved.
class test_cache {
    using core_type = pcm::hybrid_pcm_cache<float, test_abort>;
public:
    static inline int alive = 0;
    explicit test_cache(const test_chunk& chunk)
        : core_(chunk.spec, [](test_abort&) -> core_type::file_ptr {
            throw std::runtime_error("Unexpected temp-file request in stream test");
        }) { ++alive; }
    ~test_cache() { --alive; }

    void append(const test_chunk& chunk, test_abort& abort) {
        core_.append(chunk.spec,
            std::span<const float>(chunk.samples).first(chunk.frames * chunk.spec.channels), abort);
    }
    void seal() { core_.seal(); }
    pcm::pcm_format format() const { return core_.format(); }
    std::uint64_t frame_count() const { return core_.frame_count(); }
    std::size_t read_reversed(std::uint64_t pos, std::size_t limit,
                              test_chunk& output, test_abort& abort) const {
        output.frames = 0;
        output.spec = format();
        output.samples.resize(limit * output.spec.channels);
        const auto count = core_.read_reversed(pos, std::span<float>(output.samples), abort);
        output.frames = count;
        return count;
    }

private:
    core_type core_;
};

using test_stream = reverse_stream<test_cache, test_chunk>;
auto factory = [](const test_chunk& chunk) { return std::make_unique<test_cache>(chunk); };

constexpr std::size_t total = 10001;
struct test_source {
    std::size_t offset = 0;
    bool empty_first = true;
    bool operator()(test_chunk& chunk, test_abort&) {
        if (empty_first) {
            empty_first = false;
            return true;
        }
        if (offset >= total) return false;
        const auto count = (std::min)(std::size_t{317}, total - offset);
        chunk.frames = count;
        chunk.samples.resize(count * 2 + 5, -1.0f); // unused allocation tail
        for (std::size_t i = 0; i < count; ++i) {
            chunk.samples[i * 2] = static_cast<float>((offset + i) * 4);
            chunk.samples[i * 2 + 1] = static_cast<float>((offset + i) * 4 + 1);
        }
        offset += count;
        return true;
    }
};

void verify_chunk(const test_chunk& chunk, std::size_t position) {
    require(chunk.spec == pcm::pcm_format{48000, 2, 3}, "Output format changed");
    for (std::size_t i = 0; i < chunk.frames; ++i) {
        const auto original = total - 1 - position - i;
        require(chunk.samples[i * 2] == static_cast<float>(original * 4),
                "Incorrect left channel sample");
        require(chunk.samples[i * 2 + 1] == static_cast<float>(original * 4 + 1),
                "Incorrect right channel sample");
    }
}

void test_stream_lifecycle() {
    test_abort abort;
    test_stream stream;
    test_chunk output;

    require(!stream.ready(), "New stream unexpectedly ready");
    expect_throw<reverse_stream_error>([&] { (void)stream.run(output, abort); },
                                      "Run before initialize accepted");
    stream.prepare(test_source{}, factory, abort);
    require(stream.ready() && stream.cache()->frame_count() == total, "Wrong cached length");
    require(test_cache::alive == 1, "Unexpected cache instance count");
    std::size_t position = 0;
    while (stream.run(output, abort)) {
        verify_chunk(output, position);
        require(output.frames == (std::min)(test_stream::output_frames, total - position),
                "Incorrect chunk length");
        position += output.frames;
    }
    require(position == total && output.frames == 0, "Incorrect EOF");

    stream.seek(5000.0 / 48000.0, abort);
    abort.cancelled = true;
    expect_throw<aborted>([&] { (void)stream.run(output, abort); }, "Read cancellation ignored");
    abort.cancelled = false;
    require(stream.run(output, abort), "Read after cancellation failed");
    verify_chunk(output, 5000); // cancellation must not advance the position

    stream.seek(1.0e5, abort);
    require(!stream.run(output, abort), "Seek beyond EOF returned samples");
    stream.seek(-0.2, abort);
    require(stream.run(output, abort), "Seek back after EOF failed");
    verify_chunk(output, 0);

    stream.prepare(test_source{}, factory, abort);
    require(test_cache::alive == 1, "Reinitialize retained old cache");
    require(stream.run(output, abort), "Reinitialized stream failed");
    verify_chunk(output, 0);
    stream.reset();
    require(!stream.ready() && test_cache::alive == 0, "Cache survived reset");
}

void test_stream_failures() {
    test_abort abort;
    test_stream stream;

    const auto empty = [](test_chunk&, test_abort&) { return false; };
    expect_throw<reverse_stream_error>([&] { stream.prepare(empty, factory, abort); },
                                      "Empty source accepted");
    const auto endless_empty = [](test_chunk&, test_abort&) { return true; };
    expect_throw<reverse_stream_error>([&] { stream.prepare(endless_empty, factory, abort); },
                                      "Infinite empty chunks accepted");

    // Already-ready cache must be released, including when a new decode fails.
    stream.prepare(test_source{}, factory, abort);
    test_source source;
    expect_throw<std::runtime_error>([&] {
        stream.prepare([&](test_chunk& chunk, test_abort& a) {
            if (source.offset >= 317) throw std::runtime_error("Source read failure");
            return source(chunk, a);
        }, factory, abort);
    }, "Source error swallowed");
    require(!stream.ready() && test_cache::alive == 0, "Cache survived source error");

    source = {};
    expect_throw<aborted>([&] {
        stream.prepare([&](test_chunk& chunk, test_abort& a) {
            if (source.offset >= 317) a.cancelled = true;
            return source(chunk, a);
        }, factory, abort);
    }, "Decode cancellation ignored");
    abort.cancelled = false;
    require(!stream.ready() && test_cache::alive == 0, "Cache survived cancellation");

    source = {};
    expect_throw<std::invalid_argument>([&] {
        stream.prepare([&](test_chunk& chunk, test_abort& a) {
            const bool result = source(chunk, a);
            if (source.offset > 317) chunk.spec.sample_rate = 44100;
            return result;
        }, factory, abort);
    }, "Format change accepted");
    require(!stream.ready() && test_cache::alive == 0, "Cache survived format change");
}

} // namespace

void run_reverse_stream_tests() {
    test_playlist_destination_preferences();
    test_paths();
    test_source_title();
    test_toggle_locations();
    test_seek();
    test_stream_lifecycle();
    test_stream_failures();
    std::cout << "Reverse URL, original filename/title fallback, playlist destination preference, selection order/subsong toggling, exact frame seeking, decode lifecycle and failure/cancellation tests passed\n";
}

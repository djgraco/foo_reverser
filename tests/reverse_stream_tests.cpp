#include "../src/reverse_path.h"
#include "../src/network_file.h"
#include "../src/reverse_playback.h"
#include "../src/reverse_preferences.h"
#include "../src/reverse_playlist.h"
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
    require(std::string_view(default_new_playlist_name) == "Reversed", "Wrong default new playlist name");
    require(normalize_new_playlist_name("") == "Reversed", "Empty new playlist name must use default");
    require(normalize_new_playlist_name(" \t\r\n") == "Reversed", "Whitespace-only new playlist name must use default");
    require(normalize_new_playlist_name(" New reverse mixes ") == " New reverse mixes ",
            "Custom new playlist name changed");
    require(std::string_view(default_dedicated_playlist_name) == "Reversed", "Wrong default dedicated playlist name");
    require(normalize_dedicated_playlist_name("") == "Reversed", "Empty playlist name must use default");
    require(normalize_dedicated_playlist_name(" \t\r\n") == "Reversed", "Whitespace-only name must use default");
    require(normalize_dedicated_playlist_name("Reverse Mixes (2026)") == "Reverse Mixes (2026)",
            "Custom playlist name changed");
    const std::string utf8_name = "Nagrania odwr\xc3\xb3" "cone";
    require(normalize_dedicated_playlist_name(utf8_name) == utf8_name, "UTF-8 playlist name changed");
    require(normalize_dedicated_playlist_name(" Reversed ") == " Reversed ", "Non-empty name must be preserved");
    require(normalize_new_playlist_name(utf8_name) == utf8_name, "UTF-8 new playlist name changed");

    // Fresh settings and migration from a previously customized dedicated
    // name: the new key starts at Reversed, without copying the old name.
    const playlist_name_settings defaults;
    require(defaults.new_playlist == "Reversed" && defaults.dedicated_playlist == "Reversed",
            "Playlist defaults changed");
    playlist_name_settings migrated{default_new_playlist_name, "My dedicated playlist"};
    migrated.normalize();
    require(migrated.new_playlist == "Reversed" && migrated.dedicated_playlist == "My dedicated playlist",
            "Existing dedicated name lost or copied into new name");
    require(migrated != defaults, "Changed dedicated name was not detected");
    auto pending = migrated;
    pending.new_playlist = utf8_name;
    require(pending != migrated && pending.dedicated_playlist == migrated.dedicated_playlist,
            "Changing the new name affected the dedicated name");
    const auto ordinary_new = plan_reverse_command(reverse_command::reverse, playlist_destination_mode::create_new);
    const auto ordinary_dedicated = plan_reverse_command(reverse_command::reverse, playlist_destination_mode::append_dedicated);
    const auto fallback = plan_reverse_command(reverse_command::reverse_in_place, playlist_destination_mode::create_new);
    require(pending.for_destination(ordinary_new.insertion_destination) == utf8_name,
            "New-playlist mode did not select the new name");
    require(pending.for_destination(ordinary_dedicated.insertion_destination) == "My dedicated playlist",
            "Append mode did not select the dedicated name");
    require(pending.for_destination(fallback.insertion_destination) == "My dedicated playlist",
            "In-place fallback accidentally selected the new name");
    pending.dedicated_playlist = " \t";
    pending.normalize();
    require(pending.new_playlist == utf8_name && pending.dedicated_playlist == "Reversed",
            "Blank dedicated name changed the new name");
    pending = {" \t", "Custom dedicated"};
    pending.normalize();
    require(pending.new_playlist == "Reversed" && pending.dedicated_playlist == "Custom dedicated",
            "Blank new name changed the dedicated name");
    pending = {};
    require(pending == defaults, "Reset failed to restore both default names");
    require(migrated.dedicated_playlist == "My dedicated playlist", "Pending reset changed applied settings");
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

void test_reverse_command_plan() {
    require(static_cast<unsigned>(reverse_command::count) == 2, "Unexpected menu item count");
    for (const auto mode : {playlist_destination_mode::create_new,
                            playlist_destination_mode::append_dedicated}) {
        const auto ordinary = plan_reverse_command(reverse_command::reverse, mode);
        require(!ordinary.try_in_place && ordinary.insertion_destination == mode,
                "Reverse did not respect its configured destination");
        const auto in_place = plan_reverse_command(reverse_command::reverse_in_place, mode);
        require(in_place.try_in_place &&
                in_place.insertion_destination == playlist_destination_mode::append_dedicated,
                "Reverse in place must be independent of the ordinary Reverse setting");
    }
}

void test_one_shot_playback() {
    // The positions, not handle equality alone, distinguish multiple
    // occurrences of a track in the selection.
    require(!playback_selection_index({}, 0), "Empty selection chose a track");
    require(playback_selection_index({7}, 9) == 0, "One selected track lost to a different focus");
    require(playback_selection_index({1, 4, 8}, 4) == 1, "Focused noncontiguous selection not chosen");
    require(playback_selection_index({1, 4, 8}, 8) == 2, "Last focused selection not chosen");
    require(!playback_selection_index({1, 4, 8}, 3), "Unselected focus chose an arbitrary track");
    require(!playback_selection_index({1, 4, 8}, (std::numeric_limits<std::size_t>::max)()),
            "Missing focus chose an arbitrary track");

    struct queue_entry {
        int handle, playlist, row;
        bool operator==(const queue_entry&) const = default;
    };
    const queue_entry target{123, -1, -1};
    struct queue_fixture {
        queue_entry target;
        std::vector<queue_entry> items, original;
        std::size_t capacity = 256;
        unsigned adds = 0, starts = 0, removes = 0;
        unsigned fail_add = 0, fail_remove = 0, external_add = 0;
        bool after_mutation = false, persistent_failure = false;
        bool start_throws = false, consume_before_throw = false, async_start = false;
        bool invalid_requeue = false;

        explicit queue_fixture(queue_entry t, std::vector<queue_entry> entries = {})
            : target(t), items(entries), original(std::move(entries)) {}
        static bool failed(unsigned nth, unsigned count, bool persistent) {
            return nth != 0 && (nth == count || (persistent && count > nth));
        }
        bool can_add(const queue_entry& entry) const {
            return !invalid_requeue || entry.handle != 9;
        }
        void add(const queue_entry& entry) {
            ++adds;
            const bool fail = failed(fail_add, adds, persistent_failure);
            if (fail && !after_mutation) throw std::runtime_error("SDK add threw");
            if (items.size() < capacity) items.push_back(entry);
            if (external_add == adds) items.push_back({987, -1, -1});
            if (fail) throw std::runtime_error("SDK add threw after insertion");
        }
        void remove(std::size_t row) {
            ++removes;
            const bool fail = failed(fail_remove, removes, persistent_failure);
            if (fail && !after_mutation) throw std::runtime_error("SDK remove threw");
            require(row < items.size(), "Invalid simulated queue removal");
            items.erase(items.begin() + static_cast<std::ptrdiff_t>(row));
            if (fail) throw std::runtime_error("SDK remove threw after removal");
        }
        void start() {
            ++starts;
            auto expected = original;
            expected.insert(expected.begin(), target);
            require(items == expected, "Playback started without the exact preserved queue");
            if (!async_start && (!start_throws || consume_before_throw)) items.erase(items.begin());
            if (start_throws) throw std::runtime_error("SDK start threw");
        }
        void play() {
            start_one_shot_reverse(target, [&] { return items; },
                [&](const queue_entry& entry) { return can_add(entry); },
                [&](const queue_entry& entry) { add(entry); },
                [&](std::size_t row) { remove(row); }, [&] { start(); });
        }
    };

    queue_fixture good(target);
    good.play();
    require(good.items.empty() && good.adds == 1 && good.starts == 1 && good.removes == 0,
            "Empty-queue one-shot did not queue and start exactly once");

    // Duplicates, same handle on different rows/playlists, standalone files,
    // and an already queued entry identical to the new temporary target.
    const std::vector<queue_entry> mixed{
        {7, 0, 3}, {9, -1, -1}, {7, 1, 2}, {7, 0, 3}, target, {7, 0, 4}
    };
    for (const auto& existing : {mixed, std::vector<queue_entry>{target}}) {
        queue_fixture busy(target, existing);
        busy.play();
        require(busy.items == existing && busy.starts == 1,
                "Existing queue order, identity or duplicates were lost");
        queue_fixture delayed(target, existing);
        delayed.async_start = true;
        delayed.play();
        auto expected = existing;
        expected.insert(expected.begin(), target);
        require(delayed.items == expected, "Asynchronous start lost its pending target or existing queue");
    }

    queue_fixture invalid(target, mixed);
    invalid.invalid_requeue = true;
    expect_throw<std::runtime_error>([&] { invalid.play(); }, "Unverified queue was accepted");
    require(invalid.items == mixed && invalid.adds == 0 && invalid.removes == 0 && invalid.starts == 0,
            "Unverified queue was modified");

    // Probe the actual capacity rather than assuming a hardcoded SDK limit.
    for (std::size_t count : {std::size_t{0}, std::size_t{1}, std::size_t{127}, std::size_t{254},
                              std::size_t{255}, std::size_t{256}}) {
        std::vector<queue_entry> entries;
        for (std::size_t i = 0; i < count; ++i) entries.push_back({static_cast<int>(i), 0, static_cast<int>(i)});
        queue_fixture near_full(target, entries);
        if (count < 255) {
            near_full.play();
            require(near_full.starts == 1, "Queue with spare rotation space refused");
        } else {
            expect_throw<std::runtime_error>([&] { near_full.play(); }, "Queue without spare space was accepted");
            require(near_full.starts == 0, "Playback started without safe rotation space");
        }
        require(near_full.items == entries, "Capacity handling lost or reordered queue entries");
    }

    // Each mutation can throw either before or after changing the queue.
    // A one-time failure must restore the exact original order and identity.
    for (const bool after : {false, true}) {
        for (unsigned nth = 1; nth <= mixed.size() + 1; ++nth) {
            queue_fixture fault(target, mixed);
            fault.fail_add = nth;
            fault.after_mutation = after;
            expect_throw<std::runtime_error>([&] { fault.play(); }, "Add exception ignored");
            require(fault.items == mixed && fault.starts == 0, "Add exception did not restore original queue");
        }
        for (unsigned nth = 1; nth <= mixed.size(); ++nth) {
            queue_fixture fault(target, mixed);
            fault.fail_remove = nth;
            fault.after_mutation = after;
            expect_throw<std::runtime_error>([&] { fault.play(); }, "Remove exception ignored");
            require(fault.items == mixed && fault.starts == 0, "Remove exception did not restore original queue");
        }
    }
    for (const bool consumed : {false, true}) {
        queue_fixture fault(target, mixed);
        fault.start_throws = true;
        fault.consume_before_throw = consumed;
        expect_throw<std::runtime_error>([&] { fault.play(); }, "Start exception ignored");
        require(fault.items == mixed && fault.starts == 1,
                "Start exception lost or reordered the original queue");
    }
    queue_fixture changed(target, mixed);
    changed.external_add = 1;
    expect_throw<std::runtime_error>([&] { changed.play(); }, "External queue change was accepted");
    auto with_external = mixed;
    with_external.push_back(target);
    with_external.push_back({987, -1, -1});
    require(changed.items == with_external && changed.starts == 0 && changed.removes == 0,
            "An ambiguous queue was modified further");

    // A persistent failure after one successful rotation can prevent exact
    // order recovery, but must not discard an original entry. Warn instead.
    queue_fixture persistent(target, mixed);
    persistent.fail_add = 3;
    persistent.persistent_failure = true;
    bool warned = false;
    try { persistent.play(); } catch (const std::runtime_error& e) {
        warned = std::string_view(e.what()).find("could not be fully restored") != std::string_view::npos;
    }
    auto rotated = mixed;
    std::rotate(rotated.begin(), rotated.begin() + 1, rotated.end());
    require(warned && persistent.items == rotated && persistent.starts == 0,
            "Persistent failure was hidden or discarded an original entry");

    queue_fixture refused_cleanup(target, mixed);
    refused_cleanup.fail_remove = 1;
    refused_cleanup.persistent_failure = true;
    expect_throw<std::runtime_error>([&] { refused_cleanup.play(); }, "Cleanup failure was hidden");
    auto with_copy = mixed;
    with_copy.push_back(target);
    with_copy.push_back(mixed.front());
    require(refused_cleanup.items == with_copy && refused_cleanup.starts == 0,
            "Failed cleanup discarded original or ambiguous entries");
}

void test_replace_selection() {
    // Includes both selected and unselected copies of the same handle,
    // a different subsong, an already reversed track, and selection gaps.
    const std::string source = "file://C:/album.flac";
    const std::string other = "file://C:/other.wav";
    const std::vector<reverse_location> original{
        {source, 7}, {source, 7}, {other, 0}, {source, 18},
        {source, 7}, {make_reverse_path(other), 0}, {source, 7}
    };
    const std::vector<std::size_t> selected{1, 3, 5, 6};
    const auto same = [](const reverse_location& a, const reverse_location& b) {
        return a.path == b.path && a.subsong == b.subsong;
    };
    const auto same_playlist = [&](const auto& a, const auto& b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), same);
    };
    auto identify = [&](const auto& rows, const auto& positions, const auto& command_tracks) {
        return match_playlist_selection(rows.size(), command_tracks.size(),
            [&](auto&& visit) {
                for (const auto position : positions) {
                    // Simulate enumerating only selected items as the SDK does.
                    if (!visit(position, rows.at(position))) break;
                }
            },
            [&](std::size_t i, const auto& row) { return same(command_tracks[i], row); });
    };
    auto selection_of = [&](const auto& rows) {
        std::vector<reverse_location> result;
        for (const auto position : selected) result.push_back(rows[position]);
        return result;
    };
    const auto command_tracks = selection_of(original);
    const auto positions = identify(original, selected, command_tracks);
    require(positions && *positions == selected, "Noncontiguous/duplicate selection not identified by position");

    auto mismatched = command_tracks;
    mismatched[1].subsong = 7;
    require(!identify(original, selected, mismatched), "Subsong mismatch authorized replacement");
    mismatched = command_tracks;
    std::swap(mismatched[1], mismatched[2]);
    require(!identify(original, selected, mismatched), "Mismatched command order authorized replacement");
    mismatched = command_tracks;
    mismatched.pop_back();
    require(!identify(original, selected, mismatched), "Extra selected row not rejected");
    mismatched = command_tracks;
    mismatched.push_back(command_tracks[0]);
    require(!identify(original, selected, mismatched), "Missing selected row not rejected");
    require(!identify(original, selected, std::vector<reverse_location>{}), "Empty context authorized replacement");
    require(!identify(original, std::vector<std::size_t>{1, 3, 5, 1}, command_tracks),
            "Repeated or unordered position accepted");

    for (const bool reverse_order : {false, true}) {
        auto rows = original;
        std::vector<reverse_location> undo_snapshot;
        std::size_t backups = 0, replacements = 0, restores = 0;
        auto backup = [&] { undo_snapshot = rows; ++backups; };
        auto restore = [&] { rows = undo_snapshot; ++restores; return true; };
        auto toggle = [&] {
            auto current = selection_of(rows);
            const auto match = identify(rows, selected, current);
            require(match && *match == selected, "Selected rows changed before repeated toggle");
            std::vector<reverse_location> targets;
            for (std::size_t i = 0; i < current.size(); ++i) {
                const auto& item = current[playlist_source_index(i, current.size(), reverse_order)];
                targets.push_back(toggle_reverse_location(item.path, item.subsong));
            }
            replace_playlist_selection(*match,
                [&](std::size_t i) { return same(current[i], targets[i]); }, backup,
                [&](std::size_t position, std::size_t i) {
                    require(position == selected[i], "Attempt to replace an unselected slot");
                    rows[position] = targets[i]; ++replacements; return true;
                }, [&](std::size_t position, std::size_t i) {
                    return same(rows[position], current[i]);
                }, restore);
        };
        toggle();
        require(backups == 1 && replacements == selected.size() && restores == 0,
                "Replacement did not create exactly one undo point");
        require(rows.size() == original.size(), "Playlist length changed");
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto it = std::find(selected.begin(), selected.end(), i);
            if (it == selected.end()) {
                require(same(rows[i], original[i]), "Unselected duplicate or track changed");
            } else {
                const auto selection_index = static_cast<std::size_t>(it - selected.begin());
                const auto& item = command_tracks[playlist_source_index(selection_index, selected.size(), reverse_order)];
                require(same(rows[i], toggle_reverse_location(item.path, item.subsong)),
                        "Selected position did not receive expected reversed item");
            }
        }
        const auto once = rows;
        toggle();
        require(same_playlist(rows, original), "Double in-place reversal did not restore original selection");
        require(backups == 2, "Repeated operation did not get its own undo point");
        require(restore() && same_playlist(rows, once), "Undo snapshot failed to restore complete prior batch");
    }

    auto rows = original;
    std::vector<reverse_location> snapshot;
    std::size_t backups = 0, restores = 0, attempts = 0;
    auto backup = [&] { snapshot = rows; ++backups; };
    auto restore = [&] { rows = snapshot; ++restores; return true; };
    const auto still_original = [&](std::size_t position, std::size_t) {
        return same(rows[position], original[position]);
    };
    const auto never_unchanged = [](std::size_t) { return false; };
    replace_playlist_selection(*positions, [](std::size_t) { return true; }, backup,
        [&](std::size_t, std::size_t) { ++attempts; return true; }, still_original, restore);
    require(backups == 0 && attempts == 0 && restores == 0, "No-op created a spurious undo point");

    expect_throw<std::runtime_error>([&] {
        replace_playlist_selection(*positions, never_unchanged, backup,
            [&](std::size_t, std::size_t) { ++attempts; return false; }, still_original, restore);
    }, "First replacement failure ignored");
    require(backups == 1 && attempts == 1 && restores == 0 && same_playlist(rows, original),
            "First failure attempted unwanted changes or restoration");

    expect_throw<std::runtime_error>([&] {
        replace_playlist_selection(*positions, never_unchanged, backup,
            [&](std::size_t position, std::size_t i) {
                ++attempts;
                if (i == 1) return false;
                const auto& item = rows[position];
                rows[position] = toggle_reverse_location(item.path, item.subsong);
                return true;
            }, still_original, restore);
    }, "Partial replacement failure ignored");
    require(backups == 2 && attempts == 3 && restores == 1 && same_playlist(rows, original),
            "Partial failure did not restore the full batch");

    // A replacement may change its row before an SDK notification throws.
    // Even the first call must then roll back, despite no successful return.
    expect_throw<std::runtime_error>([&] {
        replace_playlist_selection(*positions, never_unchanged, backup,
            [&](std::size_t position, std::size_t) -> bool {
                rows[position] = toggle_reverse_location(rows[position].path, rows[position].subsong);
                throw std::runtime_error("SDK notification failed after replacement");
            }, still_original, restore);
    }, "First replacement exception ignored");
    require(backups == 3 && restores == 2 && same_playlist(rows, original),
            "Failure after changing the first row did not restore it");

    expect_throw<std::runtime_error>([&] {
        replace_playlist_selection(*positions, never_unchanged, backup,
            [&](std::size_t position, std::size_t i) {
                if (i == 1) throw std::runtime_error("SDK replacement failed");
                rows[position] = toggle_reverse_location(rows[position].path, rows[position].subsong);
                return true;
            }, still_original, [&] { ++restores; return false; });
    }, "Restore refusal ignored");
    require(backups == 4 && restores == 3, "Unexpected failure did not attempt a rollback");
    require(same(rows[0], original[0]) && same(rows[3], original[3]),
            "Failed restore modified unrelated rows");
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
        "file://", R"(file://\\server\share)",
        R"(file://\\?\UNC\server\share)", "https://user@example.test/track.wav",
        make_reverse_path(sources[0]), std::string("file://C:/abc\0def", 17)
    };
    for (const auto& source : bad_sources) {
        expect_throw<std::invalid_argument>([&] { (void)make_reverse_path(source); },
                                            "Invalid source path was accepted");
    }

    // Encode invalid payloads independently to exercise the parser, not just
    // the URL builder. Reverser paths must never recurse or open an unsupported URL.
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

    constexpr std::string_view network = "ftp://example.test/stream";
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

void test_network_paths() {
    const std::string paths[] = {
        R"(file://\\server\share\track.wav)",
        R"(file://\\DHT\Emisja\Folder A\track & #1.flac)",
        R"(file://\\?\UNC\server\share\long folder\track.wav)",
        R"(file://\\?\unc\server\share\track.mp3)",
        "file:////server/share/folder/track.ogg",
        "file:////192.168.1.5/music/Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87.wav",
        R"(file://\\server\C$\archive\track.wav)"
    };
    for (const auto& source : paths) {
        require(is_unc_source_path(source) && !is_local_source_path(source),
                "UNC misclassified as local drive");
        require(can_toggle_location(source, 7), "Network file menu disabled");
        const auto location = toggle_reverse_location(source, 7);
        const auto normal = toggle_reverse_location(location.path, location.subsong);
        require(normal.path == source && normal.subsong == 7, "UNC path or subsong changed");
    }
    require(source_filename(paths[1]) == "track & #1.flac", "UNC title fallback changed");
    require(is_local_source_path(R"(file://Z:\Music\track.wav)"), "Mapped drive lexical path rejected");
    for (const auto source : {
            R"(file://\\server)", R"(file://\\server\share)", R"(file://\\server\share\)",
            R"(file://\\.\pipe\name)", R"(file://\\server\pipe\name)",
            R"(file://\\server\IPC$\name)", R"(file://\\server\PiPe.\name)",
            R"(file://\\server\mailslot\name)", R"(file://\\?\GLOBALROOT\Device\x)",
            R"(file://\\?\UNC\server\share)", R"(file://\\server\share\..\track.wav)",
            R"(file://\\server\share\file.wav:ads)", R"(file://\\server\share\\track.wav)",
            R"(file://\\server@SSL\DavWWWRoot\track.wav)", "smb://server/share/track.wav",
            "file://server/share/track.wav"}) {
        require(!is_unc_source_path(source) && !can_toggle_location(source),
                "Unsafe or unsupported UNC path enabled");
        expect_throw<std::invalid_argument>([&] { (void)make_reverse_path(source); },
                                            "Invalid UNC source accepted");
    }
}

void test_network_file_policy() {
    using namespace network_file;
    require(classify(false, false, false) == access::local, "Local disk misclassified");
    require(classify(false, true, false) == access::unsupported_remote, "Remote stream accepted");
    require(classify(false, true, true) == access::unsupported_remote, "Ambiguous remote drive accepted");
    require(classify(false, false, true) == access::share, "Known mapped drive rejected");
    require(classify(true, false, false) == access::share, "Legacy SDK UNC rejected");
    require(classify(true, true, true) == access::share, "Explicit UNC with remote attribute rejected");
    const identity original{100, 42}, changed_size{101, 42}, changed_time{100, 43};
    const identity unknown_size{std::nullopt, 42}, unknown_time{100, std::nullopt};
    require_file(original, true);
    check_consistent(original, unknown_time); // SDK handle may lack timestamp support.
    check_unchanged(original, original);
    check_unchanged(unknown_time, original);
    expect_throw<source_error>([&] { require_file(original, false); }, "Nonseekable share accepted");
    expect_throw<source_error>([&] { require_file(unknown_size, true); }, "Unknown file size accepted");
    expect_throw<source_error>([] { require_file(identity{0, 42}, true); }, "Empty share file accepted");
    for (const auto& bad : {changed_size, changed_time, unknown_size, unknown_time})
        expect_throw<source_error>([&] { check_unchanged(original, bad); }, "Changed share identity accepted");
    // Size and time accounting remain 64-bit on Win32.
    const identity large{9ull * 1024 * 1024 * 1024, 0x1234567887654321ull};
    require_file(large, true);
    check_unchanged(large, large);
}

void test_macos_paths() {
    constexpr auto mac = path_style::macos;
    const std::array<std::pair<std::string, std::string>, 6> sources{{
        {"file:///Users/listener/Music/Track.flac", "Track.flac"},
        {"file://~/Music/Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87.wav", "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87.wav"},
        {"file:///Volumes/USB/track #1%2.mp3", "track #1%2.mp3"},
        {"file:///Volumes/SMB/album/track.flac", "track.flac"},
        {R"(file:///Users/me/Music/take\2.wav)", R"(take\2.wav)"},
        {"file://~/recording", "recording"},
    }};
    for (const auto& [source, expected] : sources) {
        require(is_macos_file_source(source) && !is_windows_file_source(source), "Mac path classification failed");
        require(can_toggle_location(source, 7, mac), "Mac source menu disabled");
        const auto location = toggle_reverse_location(source, 7, mac);
        require(location.subsong == 7 && get_source_path(location.path, mac) == source,
                "Mac source bytes/subsong changed");
        const auto restored = toggle_reverse_location(location.path, 7, mac);
        require(restored.path == source && restored.subsong == 7, "Mac reverse toggle not reversible");
        require(source_filename(source, mac) == expected, "Mac filename fallback changed");
        test_metadata meta;
        ensure_source_title(meta, source, mac);
        require(meta.tags["TITLE"] == std::vector<std::string>{expected}, "Mac TITLE fallback failed");
        expect_throw<std::invalid_argument>([&] { (void)get_source_path(location.path); },
                                            "Mac virtual location accepted on Windows");
    }
    const std::array<std::string, 14> invalid{{
        "", "/Users/me/a.wav", "file://", "file:///", "file://~/",
        "file://~other/music.wav", "file://a.wav", "file:///Users/me/",
        "file://server/share/track.wav", "file:////server/share/track.wav",
        "file:///Users/../a.wav", "file:///Users//a.wav", "smb://server/share/a.wav",
        std::string("file:///a\0b", 11)
    }};
    for (const auto& path : invalid) {
        require(!can_toggle_location(path, 0, mac), "Invalid Mac menu path accepted");
        expect_throw<std::invalid_argument>([&] { (void)make_reverse_path(path, mac); },
                                            "Invalid Mac path encoded");
    }
    for (const char* path : {R"(file://C:\Music\track.wav)", R"(file://\\server\share\track.wav)"}) {
        require(!can_toggle_location(path, 0, mac), "Windows file accepted as Mac path");
        expect_throw<std::invalid_argument>([&] { (void)get_source_path(make_reverse_path(path), mac); },
                                            "Windows virtual location accepted on Mac");
    }
    const auto http = "https://example.test/recording.ogg?token=abc";
    require(toggle_reverse_location(make_reverse_path(http, mac), 0, mac).path == http,
            "HTTP path changed on Mac");
    using namespace network_file;
    require(classify_macos(false, false, false) == access::local, "Local Mac mount misclassified");
    require(classify_macos(true, false, false) == access::share, "Mounted share rejected with old SDK flags");
    require(classify_macos(true, true, true) == access::share, "Network Mac mount rejected");
    require(classify_macos(false, false, true) == access::share, "SDK network flag ignored");
    require(classify_macos(false, true, false) == access::unsupported_remote, "Remote stream accepted");
}

void test_http_sources() {
    using namespace foo_reverser::http;
    for (const auto url : {"http://example.test/t.wav", "HTTPS://example.test:443/f%20x.FLAC?secret=1",
                           "http://[::1]:8080/a.mp3", "https://example.test/?file=track"}) {
        require(is_file_url(url) && can_toggle_location(url), "Valid HTTP URL rejected");
        require(!can_toggle_location(url, 1), "HTTP subsong menu enabled");
        const auto reversed = toggle_reverse_location(url, 0);
        require(toggle_reverse_location(reversed.path, 0).path == url, "HTTP URL changed on toggle");
        expect_throw<std::invalid_argument>([&] { (void)toggle_reverse_location(url, 1); },
                                            "HTTP subsong accepted");
        expect_throw<std::invalid_argument>([&] { (void)toggle_reverse_location(reversed.path, 1); },
                                            "Reversed HTTP subsong accepted");
    }
    for (const auto url : {"http://", "https:///x", "https://a@b/x", "http://a%40b/x",
                          "https://b:65536/x", "https://b:0/x", "https://b:/x",
                          "https://[::1/x", "http://b\\x", "https://b/a b",
                          "http://b/a\n", "https://b/a.M3U8?x=3", "https://b/a.pls",
                          "ftp://example.test/a.wav"}) {
        require(!can_toggle_location(url), "Unsupported HTTP URL enabled");
        expect_throw<std::invalid_argument>([&] { (void)make_reverse_path(url); }, "Bad URL accepted");
    }
    require(source_filename("https://example.test/recording.wav?token=hidden#x") == "recording.wav",
            "HTTP query or fragment leaked into title");
    require(source_filename("https://example.test?token=hidden") == "HTTP audio", "Missing title fallback");
    require(extension("https://example.test/t.FLAC?x=.mp3") == "flac", "Incorrect HTTP extension");
    require(extension("https://example.test/t.w%61v").empty(), "Unsafe extension accepted");
    require(decoder_extension("https://cdn.test/file", "https://example.test/a.FLAC", "") == "flac",
            "Original extension fallback failed");
    require(decoder_extension("https://cdn.test/file", "https://example.test/file", "Audio/WAV; x=1") == "wav",
            "MIME extension fallback failed");
    require(decoder_extension("https://cdn.test/file.opus", "https://example.test/a.flac", "audio/flac") == "opus",
            "Final URL extension not preferred");
    require(decoder_extension("https://example.test/download.php?id=23", "https://example.test/download.php?id=23",
                              "Audio/MPEG") == "mp3", "PHP endpoint did not use audio MIME");
    require(decoder_extension("https://cdn.test/download.php", "https://example.test/a.ogg", "audio/mpeg") == "ogg",
            "Original audio extension lost on script redirect");
    require(decoder_extension("https://cdn.test/file.aspx", "https://example.test/download.cgi", "audio/flac") == "flac",
            "Generic endpoint did not use MIME fallback");
    require(decoder_extension("https://cdn.test/file.php", "https://example.test/download.php", "").empty(),
            "Script extension misidentified as audio format");
    require(decoder_extension("https://cdn.test/file.xyz", "https://example.test/download.php", "") == "xyz",
            "Third-party audio extension lost");

    constexpr auto mib = 1024ull * 1024;
    require(download_limit_bytes(default_download_mib) == 2048 * mib, "Default HTTP cap wrong");
    require(download_limit_bytes(-1) == mib && download_limit_bytes(100000) == 65536 * mib,
            "HTTP cap bounds wrong");
    const std::string url = "https://example.test/a.wav";
    response good;
    good.final_url = "https://cdn.example.test/a.wav";
    good.status = "200 OK";
    good.content_length = " 1024\t";
    good.content_type = "audio/wav";
    good.sdk_size = 1024;
    require(validate_response(url, good, 1024) == 1024, "Exact limit rejected");
    for (auto v : {"200", "200 OK", "HTTP/1.0 200 OK", "HTTP/1.1 200 OK\r\n",
                   "HTTP/2 200", "HTTP/2.0 200 ", "HTTP/3 200\n", " 200\tOK ",
                   "HTTP/1.1\t200 OK"}) {
        auto r = good;
        r.status = v;
        require(status_code(r.status) == 200u && validate_response(url, r, 1024) == 1024,
                "Valid HTTP 200 status representation rejected");
    }
    require(status_code("HTTP/2 206 Partial Content") == 206u, "Full HTTP 206 status not parsed");
    require(status_description("HTTP/1.1 204 No Content") == "HTTP 204", "Status diagnostic lost numeric code");
    require(status_description("") == "empty status line", "Missing status diagnostic unclear");
    const auto bad_status = status_description("HTTP/1.1 invalid\r\nvalue");
    require(bad_status.find('\r') == std::string::npos && bad_status.find('\n') == std::string::npos &&
            bad_status.find("\\r\\n") != std::string::npos, "Raw controls in status diagnostic");
    require(status_description("https://example.test/file?token=hidden").find("hidden") == std::string::npos,
            "Sensitive URL in invalid status diagnostic");
    require(status_description(std::string(200, 'x')).size() < 120, "Unbounded invalid status diagnostic");
    auto no_sdk_size = good;
    no_sdk_size.sdk_size.reset();
    require(validate_response(url, no_sdk_size, 1024) == 1024, "Valid CL without SDK size rejected");
    auto check_bad = [&](auto mutate) {
        auto r = good;
        mutate(r);
        expect_throw<source_error>([&] { (void)validate_response(url, r, 1024); },
                                   "Unsafe HTTP response accepted");
    };
    for (auto v : {"", "0", "-1", "+1024", "1024, 1024", "1024\r\n1024",
                   "18446744073709551616", "1025", "junk"})
        check_bad([&](response& r) { r.content_length = v; });
    for (auto v : {"", "OK", "206 Partial Content", "204", "302 Found", "ICY 200 OK", "2000",
                   "HTTP/1.1 2000 OK", "HTTP/1.1 20 OK", "HTTP/1 020 OK", "HTTP/foo 200 OK",
                   "HTTP/1.1 200OK", "error 200 OK", "HTTP/1.1 200 OK\r\nHTTP/1.1 500 Error",
                   "HTTP/1.1 200 OK\r\n\r\n", "200 OK\rBad"})
        check_bad([&](response& r) { r.status = v; });
    for (auto v : {"http://example.test/a.wav", "file://C:/a.wav", "https://user@host/a.wav",
                   "https://host/a.m3u8", ""})
        check_bad([&](response& r) { r.final_url = v; });
    for (auto v : {"audio/x-mpegurl", "application/vnd.apple.mpegurl; charset=utf-8",
                   "text/html", "application/dash+xml", "application/json",
                   "audio/wav\r\naudio/wav"})
        check_bad([&](response& r) { r.content_type = v; });
    check_bad([](response& r) { r.icy = true; });
    check_bad([](response& r) { r.transfer_encoding = true; });
    check_bad([](response& r) { r.content_range = "bytes 0-1023/1024"; });
    check_bad([](response& r) { r.content_range = ""; });
    check_bad([](response& r) { r.content_encoding = "gzip"; });
    check_bad([](response& r) { r.sdk_size = 1023; });
    auto identity = good;
    identity.content_encoding = "Identity";
    require(validate_response(url, identity, 1024) == 1024, "Identity encoding rejected");
    auto large = good;
    large.content_length = "5368709120";
    large.sdk_size = 5ull * 1024 * mib;
    require(validate_response(url, large, download_limit_bytes(8192)) == *large.sdk_size,
            "64-bit HTTP size truncated");

    auto full_range = good;
    full_range.status = "HTTP/1.1 206 Partial Content";
    full_range.content_range = "bytes 0-1023/1024";
    require(validate_response(url, full_range, 1024) == 1024, "Complete single range rejected");
    full_range.status = "206 Partial Content";
    full_range.content_range = " Bytes 0-1023/1024\t";
    full_range.sdk_size.reset();
    require(validate_response(url, full_range, 1024) == 1024, "Full range with no SDK size rejected");
    for (auto v : {"", "bytes 1-1024/1025", "bytes 0-511/1024", "bytes 0-1024/1024",
                   "bytes 0-1023/*", "bytes */1024", "bytes 0-1023/0", "bytes 0-1023/1025",
                   "bytes -1023/1024", "items 0-1023/1024", "bytes 0-1023/1024, bytes 0-1023/1024",
                   "bytes 0-1023/1024\r\nbytes 0-1023/1024", "bytes 0-1023/18446744073709551616",
                   "bytes 0-18446744073709551615/18446744073709551615", "bytes 0 -1023/1024",
                   "bytes 0-1023/1024/1024", "bytes 0-1023/+1024"}) {
        full_range.content_range = v;
        expect_throw<source_error>([&] { (void)validate_response(url, full_range, 1024); },
                                   "Incomplete or malformed HTTP range accepted");
    }
    full_range.content_range.reset();
    try {
        (void)validate_response(url, full_range, 1024);
        require(false, "206 without a Content-Range accepted");
    } catch (const source_error& e) {
        require(std::string_view(e.what()).find("206") != std::string_view::npos,
                "206 failure did not report status");
    }
    full_range.content_range = "bytes 0-1023/1024";
    full_range.sdk_size = 512;
    expect_throw<source_error>([&] { (void)validate_response(url, full_range, 1024); },
                               "206 with inconsistent SDK size accepted");
    full_range.sdk_size = 1024;
    full_range.content_type = "multipart/byteranges; boundary=x";
    expect_throw<source_error>([&] { (void)validate_response(url, full_range, 1024); }, "Multipart range accepted");
    full_range.content_type = "audio/wav";
    full_range.transfer_encoding = true;
    expect_throw<source_error>([&] { (void)validate_response(url, full_range, 1024); }, "Chunked full range accepted");
    full_range.transfer_encoding = false;
    full_range.content_encoding = "gzip";
    expect_throw<source_error>([&] { (void)validate_response(url, full_range, 1024); }, "Encoded full range accepted");
    full_range.content_encoding.clear();
    full_range.icy = true;
    expect_throw<source_error>([&] { (void)validate_response(url, full_range, 1024); }, "ICY full range accepted");
    full_range.icy = false;
    expect_throw<source_error>([&] { (void)validate_response(url, full_range, 1023); }, "Oversize full range accepted");
    full_range.content_length = "1";
    full_range.content_range = "bytes 0-0/1";
    full_range.sdk_size = 1;
    require(validate_response(url, full_range, 1) == 1, "One-byte full range rejected");
    large.status = "HTTP/2 206";
    large.content_range = "bytes 0-5368709119/5368709120";
    require(validate_response(url, large, download_limit_bytes(8192)) == *large.sdk_size,
            "64-bit complete range truncated");
}

void test_http_download() {
    using namespace foo_reverser::http;
    test_abort abort;
    std::vector<std::byte> source(150123), destination;
    for (std::size_t i = 0; i < source.size(); ++i)
        source[i] = static_cast<std::byte>(i % 251);
    std::size_t pos = 0;
    auto read = [&](void* p, std::size_t wanted) {
        auto n = (std::min)({wanted, std::size_t{12345}, source.size() - pos});
        std::copy_n(source.data() + pos, n, static_cast<std::byte*>(p));
        pos += n;
        return n;
    };
    auto write = [&](const void* p, std::size_t n) {
        auto data = static_cast<const std::byte*>(p);
        destination.insert(destination.end(), data, data + n);
    };
    download_exact(source.size(), read, write, abort);
    require(destination == source, "HTTP snapshot changed bytes");
    pos = 0; destination.clear();
    expect_throw<source_error>([&] { download_exact(source.size() + 1, read, write, abort); },
                               "Truncated HTTP body accepted");
    pos = 0; destination.clear();
    expect_throw<source_error>([&] { download_exact(source.size() - 1, read, write, abort); },
                               "Oversized HTTP body accepted");
    require(destination.size() == source.size() - 1, "Wrote beyond Content-Length");
    pos = 0; destination.clear(); abort.cancelled = true;
    expect_throw<aborted>([&] { download_exact(source.size(), read, write, abort); }, "Abort ignored");
    require(pos == 0 && destination.empty(), "Read/write after abort");
    abort.cancelled = false;
    expect_throw<aborted>([&] {
        download_exact(source.size(), [&](void* p, std::size_t n) {
            const auto count = read(p, n);
            abort.cancelled = true;
            return count;
        }, write, abort);
    }, "Mid-read abort ignored");
    require(destination.empty(), "Wrote after mid-read abort");
    abort.cancelled = false; pos = 0;
    expect_throw<std::bad_alloc>([&] {
        download_exact(source.size(), read, [](const void*, std::size_t) { throw std::bad_alloc(); }, abort);
    }, "Allocation failure in snapshot writer swallowed");
    pos = 0;
    expect_throw<std::runtime_error>([&] {
        download_exact(source.size(), read, [](const void*, std::size_t) {
            throw std::runtime_error("write error");
        }, abort);
    }, "HTTP write failure swallowed");
    expect_throw<std::runtime_error>([&] {
        download_exact(source.size(), [](void*, std::size_t) -> std::size_t {
            throw std::runtime_error("read error");
        }, write, abort);
    }, "HTTP read failure swallowed");
    expect_throw<source_error>([&] {
        download_exact(10, [](void*, std::size_t n) { return n + 1; }, write, abort);
    }, "Invalid read count accepted");
    // Simulate a 5 GiB transfer without allocating it or writing it to disk.
    constexpr std::uint64_t total = 5ull * 1024 * 1024 * 1024 + 17;
    std::uint64_t received = 0, written = 0;
    download_exact(total, [&](void*, std::size_t n) {
        auto count = static_cast<std::size_t>((std::min)(total - received, std::uint64_t(n)));
        received += count;
        return count;
    }, [&](const void*, std::size_t n) {
        require(n <= 65536, "Unbounded HTTP copy buffer");
        written += n;
    }, abort);
    require(received == total && written == total, "Large HTTP snapshot count truncated");
    pos = 0; destination.clear();
    download_exact(source.size(), read, write, abort);
    require(destination == source, "HTTP retry failed");
}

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
    explicit test_cache(const test_chunk& chunk,
                        std::uint64_t total_limit = pcm::max_supported_pcm_bytes)
        : core_(chunk.spec, [](test_abort&) -> core_type::file_ptr {
            throw std::runtime_error("Unexpected temp-file request in stream test");
        }, core_type::default_ram_limit, total_limit) { ++alive; }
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

void test_network_verification_lifecycle() {
    test_abort abort;
    test_stream stream;
    test_chunk output;
    const network_file::identity baseline{100, 42};
    unsigned validations = 0;
    stream.prepare(test_source{}, factory, abort, [&](test_abort&) {
        require(!stream.ready(), "Cache published before source verification");
        network_file::check_unchanged(baseline, baseline);
        ++validations;
    });
    require(stream.ready() && validations == 1, "Successful share preparation failed");
    // Playback and seeks only use the PCM cache, not the network validator.
    stream.seek(5000.0 / 48000.0, abort);
    require(stream.run(output, abort), "Cached share playback failed");
    verify_chunk(output, 5000);
    require(validations == 1, "Playback attempted network validation");

    for (const auto& changed : {network_file::identity{90, 42},
                               network_file::identity{100, 43},
                               network_file::identity{std::nullopt, 42}}) {
        expect_throw<network_file::source_error>([&] {
            stream.prepare(test_source{}, factory, abort, [&](test_abort&) {
                require(!stream.ready(), "Old cache published during retry");
                network_file::check_unchanged(baseline, changed);
            });
        }, "Network verification failure ignored");
        require(!stream.ready() && test_cache::alive == 0, "Partial cache survived network file change");
    }
    expect_throw<std::runtime_error>([&] {
        stream.prepare(test_source{}, factory, abort, [](test_abort&) {
            throw std::runtime_error("Disconnected network share");
        });
    }, "Lost network share accepted");
    require(!stream.ready() && test_cache::alive == 0, "Cache survived disconnect");
    expect_throw<aborted>([&] {
        stream.prepare(test_source{}, factory, abort, [](test_abort& a) { a.cancelled = true; });
    }, "Cancellation during final verification ignored");
    abort.cancelled = false;
    require(!stream.ready() && test_cache::alive == 0, "Cache survived verification cancellation");
    stream.prepare(test_source{}, factory, abort, [&](test_abort&) {
        network_file::check_unchanged(baseline, baseline);
    });
    require(stream.ready() && stream.run(output, abort), "Retry after reconnect failed");
    verify_chunk(output, 0);
    stream.reset();
    require(test_cache::alive == 0, "Cache survived successful network test");
}

void test_completed_duration_reporting() {
    test_abort abort;
    test_stream stream;
    test_chunk output;
    std::uint64_t reported_frames = 0;
    pcm::pcm_format reported_format{};
    unsigned reports = 0;
    auto report = [&](std::uint64_t frames, pcm::pcm_format format) {
        ++reports;
        reported_frames = frames;
        reported_format = format;
    };

    // The request alone cannot publish an uninitialized or partially filled cache.
    stream.report_completed_duration(true, report);
    require(reports == 0, "Uninitialized stream reported a duration");
    test_source source;
    stream.prepare([&](test_chunk& chunk, test_abort& a) {
        stream.report_completed_duration(true, report);
        return source(chunk, a);
    }, factory, abort, [&](test_abort&) {
        stream.report_completed_duration(true, report);
    });
    require(reports == 0, "Duration reported before EOF and final verification");
    stream.report_completed_duration(false, report);
    require(reports == 0, "Known-duration local source requested a redundant update");
    stream.report_completed_duration(true, report);
    require(reports == 1 && reported_frames == total && reported_format.sample_rate == 48000,
            "Wrong completed frame count or format");
    const auto duration = decoded_duration_seconds(reported_frames, reported_format.sample_rate);
    require(seek_frame(duration, reported_format.sample_rate, reported_frames) == reported_frames,
            "Published duration did not map back to exact EOF");
    stream.seek(duration / 2, abort);
    require(stream.run(output, abort), "Seek using published duration failed");
    verify_chunk(output, seek_frame(duration / 2, 48000, total));

    // The publication snapshot only contains values, not the decoder/cache.
    stream.reset();
    stream.report_completed_duration(true, report);
    require(reports == 1 && reported_frames == total && reported_format.sample_rate == 48000,
            "Reset republished or invalidated the completed metadata snapshot");

    // A replacement preparation that fails validation, is cancelled, or
    // cannot allocate its cache must not publish the previous or partial duration.
    expect_throw<std::runtime_error>([&] {
        stream.prepare(test_source{}, factory, abort, [](test_abort&) {
            throw std::runtime_error("Verification failed");
        });
    }, "Final verification error ignored");
    stream.report_completed_duration(true, report);
    expect_throw<aborted>([&] {
        stream.prepare(test_source{}, factory, abort, [](test_abort& a) { a.cancelled = true; });
    }, "Final verification cancellation ignored");
    abort.cancelled = false;
    stream.report_completed_duration(true, report);
    expect_throw<std::bad_alloc>([&] {
        stream.prepare(test_source{}, [](const test_chunk&) -> std::unique_ptr<test_cache> {
            throw std::bad_alloc{};
        }, abort);
    }, "Duration preparation allocation failure ignored");
    stream.report_completed_duration(true, report);
    require(reports == 1 && test_cache::alive == 0, "Failed preparation reported a duration or leaked PCM");

    // Retry with a different sample rate. The report must use the new cache.
    source = {};
    stream.prepare([&](test_chunk& chunk, test_abort& a) {
        const auto result = source(chunk, a);
        chunk.spec.sample_rate = 44100;
        return result;
    }, factory, abort);
    stream.report_completed_duration(true, report);
    require(reports == 2 && reported_frames == total && reported_format.sample_rate == 44100,
            "Retry reported stale metadata");
    require(seek_frame(decoded_duration_seconds(reported_frames, 44100), 44100, total) == total,
            "44.1 kHz duration is not frame accurate");
    stream.reset();
    require(test_cache::alive == 0, "Duration reporting leaked a cache");

    // Frame counts above 32 bits must not be truncated on x86.
    constexpr std::uint64_t large_frames = (std::uint64_t{1} << 32) + 17;
    require(seek_frame(decoded_duration_seconds(large_frames, 48000), 48000, large_frames) == large_frames,
            "64-bit decoded duration lost frame accuracy");
}

void test_unknown_length_stream() {
    test_abort abort;
    test_stream stream;
    test_chunk output;
    constexpr auto bytes_per_frame = 2 * sizeof(float);
    auto capped_factory = [](std::uint64_t cap) {
        return [cap](const test_chunk& chunk) { return std::make_unique<test_cache>(chunk, cap); };
    };

    // Unknown finite source; the last frame fills the total budget exactly.
    // EOF, not a reported duration, establishes the true length.
    stream.prepare(test_source{}, capped_factory(total * bytes_per_frame), abort);
    require(stream.ready() && stream.cache()->frame_count() == total,
            "Finite source exactly at the budget was rejected");
    const auto duration = decoded_duration_seconds(stream.cache()->frame_count(),
                                                   stream.cache()->format().sample_rate);
    require(seek_frame(duration, 48000, total) == total, "Decoded duration is inconsistent");
    stream.seek(5000.0 / 48000.0, abort);
    require(stream.run(output, abort), "Could not seek in initially unknown-length source");
    verify_chunk(output, 5000);

    // One frame over the limit must invalidate the entire new cache; no
    // partial output can be played, even after a previously successful decode.
    expect_throw<pcm::pcm_cache_limit_exceeded>([&] {
        stream.prepare(test_source{}, capped_factory((total - 1) * bytes_per_frame), abort);
    }, "Source one frame over limit was accepted");
    require(!stream.ready() && test_cache::alive == 0, "Over-limit decode retained PCM");
    expect_throw<reverse_stream_error>([&] { (void)stream.run(output, abort); },
                                      "Partial over-limit PCM could be played");

    // A buggy decoder continuously produces valid PCM without EOF.
    std::size_t calls = 0;
    const auto endless = [&calls](test_chunk& chunk, test_abort&) {
        ++calls;
        chunk.frames = 317;
        chunk.samples.resize(chunk.frames * 2);
        return true;
    };
    expect_throw<pcm::pcm_cache_limit_exceeded>([&] {
        stream.prepare(endless, capped_factory(3 * 317 * bytes_per_frame), abort);
    }, "Endless nonempty decoder was not stopped");
    require(calls == 4 && !stream.ready() && test_cache::alive == 0,
            "Endless decoder was not stopped at the first over-limit chunk");

    // A failure while creating the cache must not publish a ready stream.
    expect_throw<std::bad_alloc>([&] {
        stream.prepare(test_source{}, [](const test_chunk&) -> std::unique_ptr<test_cache> {
            throw std::bad_alloc{};
        }, abort);
    }, "PCM cache allocation failure ignored");
    require(!stream.ready() && test_cache::alive == 0, "Allocation failure left a cache");

    test_source source;
    expect_throw<aborted>([&] {
        stream.prepare([&](test_chunk& chunk, test_abort& a) {
            if (source.offset >= 317) a.cancelled = true;
            return source(chunk, a);
        }, capped_factory(total * bytes_per_frame), abort);
    }, "Unknown-length decode cancellation ignored");
    abort.cancelled = false;
    require(!stream.ready() && test_cache::alive == 0, "Cancelled capped decode left a cache");

    // A subsequent successful initialization has no stale cap/failure state.
    stream.prepare(test_source{}, factory, abort);
    require(stream.run(output, abort), "Could not restart after capped decode failure");
    verify_chunk(output, 0);
    stream.reset();
    require(test_cache::alive == 0, "Unknown-length lifecycle leaked a cache");
}

} // namespace

void run_reverse_stream_tests() {
    test_playlist_destination_preferences();
    test_reverse_command_plan();
    test_one_shot_playback();
    test_replace_selection();
    test_paths();
    test_network_paths();
    test_macos_paths();
    std::cout << "Mac path, filename, subsong, HTTP and mount classification tests passed\n";
    test_network_file_policy();
    test_http_sources();
    test_http_download();
    std::cout << "HTTP URL, status normalization, complete range response policy, MIME fallback, snapshot byte copy, cancellation, failure, retry and 64-bit transfer tests passed\n";
    test_source_title();
    test_toggle_locations();
    test_seek();
    test_stream_lifecycle();
    test_stream_failures();
    test_network_verification_lifecycle();
    std::cout << "UNC/mapped network path policy, file identity, disconnect/change/cancellation, cache publication and retry tests passed\n";
    test_unknown_length_stream();
    test_completed_duration_reporting();
    std::cout << "Completed duration reporting passed (EOF/verification, exact length, seek, failure, cancellation, retry, 64-bit frames)\n";
    std::cout << "Unknown-length stream lifecycle passed (exact duration, seek, limit, missing EOF, cancellation, allocation failure, reinitialize)\n";
    std::cout << "Reverse URL, original filename/title fallback, playlist destination preference/command routing, one-shot playback selection, queue preservation/rollback, in-place selection matching/replacement/undo, selection order/subsong toggling, exact frame seeking, decode lifecycle and failure/cancellation tests passed\n";
}

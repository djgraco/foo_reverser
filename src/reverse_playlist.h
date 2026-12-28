#pragma once

#include "reverse_preferences.h"

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <vector>

namespace foo_reverser {

enum class reverse_command : unsigned {
    reverse = 0,
    reverse_in_place = 1,
    count = 2,
};

struct reverse_command_plan {
    bool try_in_place;
    playlist_destination_mode insertion_destination;
};

// Only the explicit in-place command may modify the selected rows. If
// it cannot identify an editable source, use the dedicated destination
// independently of the ordinary Reverse command's configured mode.
inline constexpr reverse_command_plan plan_reverse_command(
    reverse_command command, playlist_destination_mode configured) noexcept {
    if (command == reverse_command::reverse_in_place) {
        return {true, playlist_destination_mode::append_dedicated};
    }
    return {false, configured};
}

// Enumerate actual selected rows in playlist order. Identity alone is
// insufficient: the same track/subsong can occur in multiple playlist rows.
// Accept only a complete, ordered match to the context menu's selection.
template<typename EnumerateSelected, typename Matches>
std::optional<std::vector<std::size_t>> match_playlist_selection(
    std::size_t item_count, std::size_t expected_count,
    EnumerateSelected&& enumerate_selected, Matches&& matches) {
    if (expected_count == 0 || expected_count > item_count) return std::nullopt;

    std::vector<std::size_t> positions;
    positions.reserve(expected_count);
    bool valid = true;
    enumerate_selected([&](std::size_t position, const auto& item) {
        if (!valid || position >= item_count || positions.size() == expected_count ||
            (!positions.empty() && position <= positions.back()) ||
            !matches(positions.size(), item)) {
            valid = false;
            return false;
        }
        positions.push_back(position);
        return true;
    });
    if (!valid || positions.size() != expected_count) return std::nullopt;
    return positions;
}

// The caller has already checked editability and prepared every target.
// One backup covers the whole batch; skip no-op rows and never rebuild the
// playlist or touch unselected positions. An unexpected partial failure
// restores that backup if possible, otherwise the user is told to use Undo.
template<typename Unchanged, typename Backup, typename Replace, typename StillOriginal, typename Restore>
void replace_playlist_selection(const std::vector<std::size_t>& positions,
    Unchanged&& unchanged, Backup&& backup, Replace&& replace,
    StillOriginal&& still_original, Restore&& restore) {
    std::vector<std::size_t> changes;
    changes.reserve(positions.size());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        if (!unchanged(i)) changes.push_back(i);
    }
    if (changes.empty()) return;

    backup();
    std::size_t completed = 0;
    try {
        for (const auto i : changes) {
            if (!replace(positions[i], i)) {
                throw std::runtime_error("Could not replace a selected Reverse Player track");
            }
            ++completed;
        }
    } catch (...) {
        // The SDK may throw during a replacement notification, after the
        // row has already changed. Check the first attempted row before
        // deciding whether to restore, even when no call returned success.
        if (completed == 0) {
            bool untouched = false;
            try {
                const auto i = changes.front();
                untouched = still_original(positions[i], i);
            } catch (...) {
                // State could not be verified; attempt to restore the backup.
            }
            if (untouched) throw;
        }
        bool restored = false;
        try {
            restored = restore();
        } catch (...) {
            // Keep the failure visible even if the core refuses the rollback.
        }
        if (restored) {
            throw std::runtime_error("Could not replace the full selection; the playlist was restored");
        }
        throw std::runtime_error(
            "Could not replace the full selection or restore the playlist. Use Undo to restore it");
    }
}

} // namespace foo_reverser

#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <vector>

namespace foo_reverser {

// A single selected row is unambiguous. For multiple selected rows,
// use the focused row, not whichever copy of a track is found first.
// With no matching focus, do not choose an arbitrary selected row.
inline std::optional<std::size_t> playback_selection_index(
    const std::vector<std::size_t>& positions, std::size_t focus) {
    if (positions.size() == 1) return 0;
    const auto it = std::find(positions.begin(), positions.end(), focus);
    if (it == positions.end()) return std::nullopt;
    return static_cast<std::size_t>(it - positions.begin());
}

enum class one_shot_queue_state {
    empty,
    target_only,
    other,
};

// First integration stage: do not touch an existing playback queue.
// The core consumes the single virtual item when starting Next.
// On a synchronous failure, remove only the sole item we added, never
// flush a queue or remove a potentially unrelated item.
template<typename Inspect, typename Add, typename Start, typename Remove>
void start_one_shot_reverse(Inspect&& inspect, Add&& add, Start&& start, Remove&& remove) {
    if (inspect() != one_shot_queue_state::empty) {
        throw std::runtime_error(
            "Play reverse currently requires an empty playback queue. The existing queue was left unchanged.");
    }

    try {
        add();
        if (inspect() != one_shot_queue_state::target_only) {
            throw std::runtime_error("Could not safely queue the selected Reverse Player track");
        }
        start();
    } catch (...) {
        // A notification can fail after modifying the queue. Try to undo
        // our addition only when it is still the sole known entry.
        bool clean = false;
        try {
            auto state = inspect();
            if (state == one_shot_queue_state::target_only) {
                remove();
                state = inspect();
            }
            clean = state == one_shot_queue_state::empty;
        } catch (...) {
            // The core may refuse removal or queue inspection.
        }
        if (!clean) {
            throw std::runtime_error(
                "Play reverse failed and the playback queue could not be verified as empty. Check the queue; unrelated entries were not removed.");
        }
        throw;
    }
}

} // namespace foo_reverser

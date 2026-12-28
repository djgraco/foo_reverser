#pragma once

#include <algorithm>
#include <cstddef>
#include <exception>
#include <optional>
#include <stdexcept>
#include <utility>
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

// The SDK exposes append and remove, but no atomic prepend. Append the
// temporary target, then rotate each original entry behind it. Always add
// an exact copy before removing the old entry, so even a failed append
// cannot lose an original. A nonempty queue needs a spare rotation slot
// in addition to the target slot. Refuse rather than remove first.
// Compare full queue entries (including playlist and item associations),
// not just handles, before and after each mutation.
template<typename Item, typename Inspect, typename CanAdd, typename Add, typename Remove, typename Start>
void start_one_shot_reverse(const Item& target, Inspect&& inspect, CanAdd&& can_add,
                            Add&& add, Remove&& remove, Start&& start) {
    const auto original = inspect();
    for (const auto& entry : original) {
        if (!can_add(entry)) {
            throw std::runtime_error("Play reverse could not verify an existing playback queue entry. The queue was left unchanged.");
        }
    }

    auto current = original;
    bool known = true, pending_copy = false, start_requested = false;
    std::optional<std::size_t> target_index;

    const auto unexpected = [] {
        return std::runtime_error("Play reverse failed: the playback queue changed unexpectedly. Check the queue; no further changes were attempted.");
    };
    const auto confirm = [&] {
        try {
            if (inspect() == current) return;
        } catch (...) {
            // An uninspectable queue is just as unsafe as a different one.
        }
        known = false;
        throw unexpected();
    };

    // A core notification may throw after applying a mutation. Journal the
    // exact observed state even in that case, for safe best-effort recovery.
    const auto change = [&](auto&& action, std::vector<Item> next,
                            auto&& applied, const char* refused) {
        confirm();
        std::exception_ptr failure;
        try { action(); } catch (...) { failure = std::current_exception(); }
        std::vector<Item> observed;
        try { observed = inspect(); } catch (...) {
            known = false;
            throw unexpected();
        }
        if (observed == next) {
            current = std::move(next);
            applied();
        } else if (observed != current) {
            known = false;
            throw unexpected();
        } else if (!failure) {
            throw std::runtime_error(refused);
        }
        if (failure) std::rethrow_exception(failure);
    };
    const auto append = [&](const Item& entry, auto&& applied) {
        if (!can_add(entry)) {
            throw std::runtime_error("Play reverse could not verify a playback queue entry");
        }
        auto next = current;
        next.push_back(entry);
        change([&] { add(entry); }, std::move(next), applied,
            "Play reverse needs space for the temporary track and a safe queue rotation. The playback queue may be full.");
    };
    const auto erase = [&](std::size_t index, auto&& applied) {
        auto next = current;
        next.erase(next.begin() + static_cast<std::ptrdiff_t>(index));
        change([&] { remove(index); }, std::move(next), applied,
            "Could not safely remove a playback queue entry");
    };
    const auto discard_copy = [&] {
        if (pending_copy) erase(current.size() - 1, [&] { pending_copy = false; });
    };
    const auto remove_target = [&] {
        if (target_index) erase(*target_index, [&] { target_index.reset(); });
    };
    const auto finish_rotation = [&] {
        while (*target_index > 0) {
            const Item first = current.front();
            append(first, [&] { pending_copy = true; });
            erase(0, [&] { pending_copy = false; --*target_index; });
        }
    };

    try {
        append(target, [&] { target_index = original.size(); });
        finish_rotation();
        confirm();
        start_requested = true;
        // On success the core owns consumption of the first item, possibly
        // asynchronously. The remaining items are already in original order.
        start();
    } catch (...) {
        const auto failure = std::current_exception();
        if (known && start_requested) {
            try {
                // The core may have consumed the target before throwing.
                const auto observed = inspect();
                if (observed == original) {
                    current = original;
                    target_index.reset();
                } else if (observed != current) {
                    known = false;
                }
            } catch (...) { known = false; }
        }
        if (known) {
            try {
                discard_copy();
                if (target_index) {
                    // If no originals have moved, just remove the target at
                    // the end. Otherwise finish rotating to restore order.
                    if (*target_index != original.size()) finish_rotation();
                    remove_target();
                }
            } catch (...) {
                // If restoring order fails, at least remove our confirmed
                // extra entries, without deleting any original entry.
                if (known) {
                    try { discard_copy(); remove_target(); } catch (...) {}
                }
            }
        }
        if (!known) throw unexpected();
        confirm();
        if (current != original) {
            throw std::runtime_error("Play reverse failed and the original playback queue could not be fully restored. Check the queue; no original entry was intentionally discarded.");
        }
        std::rethrow_exception(failure);
    }
}

} // namespace foo_reverser

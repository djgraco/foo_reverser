#include "reverse_path.h"
#include "reverse_preferences.h"

#include <foobar2000/SDK/foobar2000-lite.h>
#include <foobar2000/SDK/contextmenu.h>
#include <foobar2000/SDK/autoplaylist.h>
#include <foobar2000/SDK/configStore.h>
#include <foobar2000/SDK/playlist.h>
#include <foobar2000/SDK/popup_message.h>

namespace foo_reverser {
namespace {

constexpr char menu_name[] = "Reverse (foo_reverser)";
constexpr char new_playlist_base_name[] = "Reversed";
constexpr char dedicated_playlist_key[] = "foo_reverser.dedicated_playlist_guid";

std::string next_playlist_name(playlist_manager& playlists, const char* playlist_base_name) {
    if (playlists.find_playlist(playlist_base_name) == SIZE_MAX) {
        return playlist_base_name;
    }
    for (std::size_t suffix = 2; ; ++suffix) {
        auto name = std::string(playlist_base_name) + " (" + std::to_string(suffix) + ")";
        if (playlists.find_playlist(name.c_str()) == SIZE_MAX) {
            return name;
        }
    }
}

struct destination_playlist {
    t_size index;
    bool newly_created;
};

bool can_append_to_dedicated(playlist_manager_v5& playlists, t_size index) {
    // Never edit a locked playlist or an autoplaylist, even if it is our
    // former dedicated destination. Do not rely on its name or position.
    return index < playlists.get_playlist_count() &&
        !playlists.playlist_lock_is_present(index) &&
        !autoplaylist_manager::get()->is_client_present(index);
}

destination_playlist choose_destination(playlist_manager_v5& playlists,
                                       playlist_destination_mode mode) {
    const bool reuse = mode == playlist_destination_mode::append_dedicated;
    if (reuse) {
        const auto id = fb2k::configStore::get()->getConfigGUID(dedicated_playlist_key);
        if (id != pfc::guid_null) {
            const auto index = playlists.find_playlist_by_guid(id);
            if (can_append_to_dedicated(playlists, index)) return {index, false};
        }
    }

    // The preference controls the name only when making a destination;
    // an existing dedicated playlist is never renamed or adopted by name.
    const std::string base_name = reuse ? get_dedicated_playlist_name() : std::string(new_playlist_base_name);
    const auto name = next_playlist_name(playlists, base_name.c_str());
    const auto index = playlists.create_playlist(name.c_str(), SIZE_MAX, SIZE_MAX);
    if (index == SIZE_MAX) throw std::runtime_error("Could not create a Reverse Player playlist");
    if (reuse) {
        const auto id = playlists.playlist_get_guid(index);
        if (id == pfc::guid_null) {
            throw std::runtime_error("Could not identify the dedicated Reverse Player playlist");
        }
        fb2k::configStore::get()->setConfigGUID(dedicated_playlist_key, id);
    }
    return {index, true};
}

class reverse_contextmenu : public contextmenu_item_simple {
public:
    GUID get_parent() override { return contextmenu_groups::utilities; }
    unsigned get_num_items() override { return 1; }

    GUID get_item_guid(unsigned) override {
        return {0xa7f861ae, 0x4190, 0x422b, {0x9d, 0xdd, 0xab, 0xde, 0x59, 0x20, 0xd4, 0x4f}};
    }

    void get_item_name(unsigned, pfc::string_base& out) override {
        out = menu_name;
    }

    bool get_item_description(unsigned, pfc::string_base& out) override {
        out = "Send the selected tracks reversed to a destination playlist, "
              "or restore original tracks for already reversed entries.";
        return true;
    }

    bool context_get_display(unsigned index, metadb_handle_list_cref tracks,
                             pfc::string_base& out, unsigned& flags,
                             const GUID&) override {
        if (index != 0 || tracks.get_count() == 0) return false;
        get_item_name(index, out);
        flags = 0;
        // Never open files on the UI thread while constructing the menu.
        // Fail the whole selection rather than silently dropping tracks.
        for (const auto& track : tracks) {
            if (!track || !can_toggle_location(track->get_path())) {
                flags = FLAG_DISABLED_GRAYED;
                break;
            }
        }
        return true;
    }

    void context_command(unsigned index, metadb_handle_list_cref tracks,
                         const GUID&) override {
        if (index != 0 || tracks.get_count() == 0) return;

        try {
            // Validate and create every destination handle before creating a
            // playlist. Snapshot the setting once and preserve duplicates and IDs.
            metadb_handle_list targets;
            auto db = metadb::get();
            const auto count = tracks.get_count();
            const bool reverse_order = get_reverse_playlist_order();
            for (std::size_t i = 0; i < count; ++i) {
                const auto track = tracks.get_item(playlist_source_index(i, count, reverse_order));
                if (!track || !can_toggle_location(track->get_path())) {
                    throw std::invalid_argument(
                        "All selected tracks must be local files or Reverse Player entries");
                }
                const auto location = toggle_reverse_location(
                    track->get_path(), track->get_subsong_index());
                auto target = db->handle_create(location.path.c_str(), location.subsong);
                if (!target) {
                    throw std::runtime_error("Could not create a Reverse Player track");
                }
                targets.add_item(target);
            }

            // Append to the selected destination, never clear its previous
            // content, and do not start playback as a side effect.
            auto playlists = playlist_manager_v5::get();
            const auto destination = choose_destination(*playlists, get_playlist_destination_mode());
            const auto destination_index = destination.index;
            const auto before = playlists->playlist_get_item_count(destination_index);
            if (targets.get_count() > SIZE_MAX - before) {
                throw std::runtime_error("Reverse Player playlist size overflow");
            }
            if (!destination.newly_created) playlists->playlist_undo_backup(destination_index);
            // The SDK's playlist_add_items() appends at the end, using the
            // established insertion path of the original create-new mode.
            if (!playlists->playlist_add_items(destination_index, targets, bit_array_true()) ||
                playlists->playlist_get_item_count(destination_index) != before + targets.get_count()) {
                // Never clear or roll back unrelated content on an unexpected
                // failure; the existing dedicated playlist has an undo point.
                throw std::runtime_error("Could not append the full selection to the Reverse Player playlist");
            }
            // Select/focus only the new batch, not entries from earlier calls.
            playlists->playlist_set_selection(destination_index, bit_array_true(),
                pfc::bit_array_range(before, targets.get_count()));
            playlists->set_active_playlist(destination_index);
            playlists->playlist_set_focus_item(destination_index, before);
            playlists->playlist_ensure_visible(destination_index, before);

            // Ask the core to load track info asynchronously, not PCM. This
            // lets tagged tracks display normally without blocking the menu.
            metadb_io_v2::get()->load_info_async(
                targets, metadb_io::load_info_default, core_api::get_main_window(),
                metadb_io_v2::op_flag_delay_ui, nullptr);
        } catch (const std::exception& e) {
            popup_message::g_complain("Reverse Player", e);
        }
    }
};

static contextmenu_item_factory_t<reverse_contextmenu> reverse_contextmenu_factory;

} // namespace
} // namespace foo_reverser

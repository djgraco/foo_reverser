#include "reverse_path.h"

#include <foobar2000/SDK/foobar2000-lite.h>
#include <foobar2000/SDK/contextmenu.h>
#include <foobar2000/SDK/advconfig_impl.h>
#include <foobar2000/SDK/playlist.h>
#include <foobar2000/SDK/popup_message.h>

namespace foo_reverser {
namespace {

constexpr char menu_name[] = "Reverse (foo_reverser)";
constexpr char playlist_base_name[] = "Reverse Player";

// Use foobar2000's own persisted Advanced Preferences; no custom UI or
// restart is necessary. The storage name is independent of other components.
constexpr GUID preferences_guid = {
    0x10cc99c7, 0xe845, 0x4831, {0xa2, 0xa7, 0x04, 0x16, 0x34, 0x90, 0x3b, 0x27}};
constexpr GUID reverse_order_guid = {
    0x6f27fbfe, 0x2daf, 0x4a77, {0x93, 0x46, 0x19, 0x5e, 0x53, 0x1e, 0x9f, 0xfc}};

static advconfig_branch_factory preferences_branch(
    "Reverse Player (foo_reverser)", preferences_guid, advconfig_entry::guid_branch_tools, 0);
static advconfig_checkbox_factory reverse_playlist_order(
    "Reverse track order when creating a playlist", "foo_reverser.reverse_playlist_order",
    reverse_order_guid, preferences_guid, 0, default_reverse_playlist_order);


std::string next_playlist_name(playlist_manager& playlists) {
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
        out = "Create a new playlist with the selected tracks reversed, "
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
            const bool reverse_order = reverse_playlist_order.get();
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

            // Always create a separate, uniquely named playlist. Never clear,
            // overwrite or modify an existing playlist or start playback here.
            auto playlists = playlist_manager::get();
            const auto name = next_playlist_name(*playlists);
            const auto index_new = playlists->create_playlist(name.c_str(), SIZE_MAX, SIZE_MAX);
            if (index_new == SIZE_MAX) {
                throw std::runtime_error("Could not create a Reverse Player playlist");
            }
            if (!playlists->playlist_add_items(index_new, targets, bit_array_true()) ||
                playlists->playlist_get_item_count(index_new) != targets.get_count()) {
                // Leave any newly created playlist intact rather than risking
                // removal of items added by another component's callbacks.
                throw std::runtime_error("Could not populate the new playlist completely");
            }
            playlists->set_active_playlist(index_new);
            playlists->playlist_set_focus_item(index_new, 0);
            playlists->playlist_ensure_visible(index_new, 0);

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

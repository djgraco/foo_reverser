#include "reverse_path.h"
#include "reverse_playback.h"
#include "reverse_playlist.h"
#include "reverse_preferences.h"

#include <foobar2000/SDK/foobar2000-lite.h>
#include <foobar2000/SDK/contextmenu.h>
#include <foobar2000/SDK/autoplaylist.h>
#include <foobar2000/SDK/configStore.h>
#include <foobar2000/SDK/playlist.h>
#include <foobar2000/SDK/menu.h>
#include <foobar2000/SDK/playback_control.h>
#include <foobar2000/SDK/popup_message.h>
#include <foobar2000/SDK/ui.h>

namespace foo_reverser {
namespace {

// Keep the command GUID from the flat menu so existing shortcuts survive.
constexpr GUID reverse_guid = {
    0xa7f861ae, 0x4190, 0x422b, {0x9d, 0xdd, 0xab, 0xde, 0x59, 0x20, 0xd4, 0x4f}};
constexpr GUID reverse_in_place_guid = {0x2ff2d95a, 0xa2d8, 0x4f59, {0x87, 0x5a, 0xd2, 0x55, 0x33, 0x98, 0x58, 0x1f}};
constexpr GUID reverse_menu_group_guid = {0x573e1dcd, 0x313d, 0x49de, {0x8f, 0x82, 0x02, 0x43, 0x0f, 0xb3, 0xd8, 0x1f}};

static contextmenu_group_popup_factory reverse_menu_group(
    reverse_menu_group_guid, contextmenu_groups::utilities, "Reverse Player");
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

bool can_edit_playlist(playlist_manager_v5& playlists, t_size index) {
    // Never edit a locked playlist or an autoplaylist in either mode.
    // The dedicated destination is resolved by GUID rather than name.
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
            if (can_edit_playlist(playlists, index)) return {index, false};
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

// Only a confirmed active-playlist selection can authorize editing the
// current playlist. A generic keyboard invocation must also identify its
// selection's source; matching handles alone could be a library selection.
bool is_active_playlist_selection(const GUID& caller) {
    if (caller == contextmenu_item::caller_active_playlist_selection) return true;
    if (caller != contextmenu_item::caller_keyboard_shortcut_list) return false;
    return ui_selection_manager_v2::get()->get_selection_type(
        ui_selection_manager_v2::flag_no_now_playing) ==
        contextmenu_item::caller_active_playlist_selection;
}

bool try_replace_current_selection(playlist_manager_v5& playlists,
                                   metadb_handle_list_cref tracks,
                                   metadb_handle_list_cref targets,
                                   const GUID& caller) {
    if (!is_active_playlist_selection(caller)) return false;
    const auto index = playlists.get_active_playlist();
    if (!can_edit_playlist(playlists, index)) return false;

    const auto item_count = playlists.playlist_get_item_count(index);
    // Enumerate the actual selected rows, not all occurrences of their tracks.
    // A changed/mismatched context cannot safely identify the intended rows.
    const auto positions = match_playlist_selection(item_count, tracks.get_count(),
        [&](auto&& visit) {
            playlists.playlist_enum_items(index,
                [&](t_size position, const metadb_handle_ptr& item, bool selected) {
                    return !selected || visit(position, item);
                }, bit_array_true());
        },
        [&](std::size_t selection_index, const metadb_handle_ptr& item) {
            return item == tracks.get_item(selection_index);
        });
    if (!positions) return false;

    // Restore precisely the original selection and focus if the core's
    // replacement notifications changed them. Prepare the mask before edits.
    pfc::bit_array_bittable selected(item_count);
    for (const auto position : *positions) selected.set(position, true);
    const auto focus = playlists.playlist_get_focus_item(index);
    // Keep an independent handle snapshot: notifications can update the
    // UI's shared selection during replacement.
    metadb_handle_list originals;
    originals.add_items(tracks);

    replace_playlist_selection(*positions,
        [&](std::size_t i) { return originals.get_item(i) == targets.get_item(i); },
        [&] { playlists.playlist_undo_backup(index); },
        [&](std::size_t position, std::size_t i) {
            return playlists.playlist_replace_item(index, position, targets.get_item(i));
        },
        [&](std::size_t position, std::size_t i) {
            metadb_handle_ptr current;
            return playlists.playlist_get_item_handle(current, index, position) &&
                current == originals.get_item(i);
        },
        [&] { return playlists.playlist_undo_restore(index); });

    playlists.playlist_set_selection(index, bit_array_true(), selected);
    if (playlists.playlist_get_focus_item(index) != focus) {
        playlists.playlist_set_focus_item(index, focus);
    }
    return true;
}

class reverse_contextmenu : public contextmenu_item_simple {
public:
    GUID get_parent() override { return reverse_menu_group_guid; }
    unsigned get_num_items() override { return static_cast<unsigned>(reverse_command::count); }

    GUID get_item_guid(unsigned index) override {
        switch (static_cast<reverse_command>(index)) {
        case reverse_command::reverse: return reverse_guid;
        case reverse_command::reverse_in_place: return reverse_in_place_guid;
        default: return pfc::guid_null;
        }
    }

    void get_item_name(unsigned index, pfc::string_base& out) override {
        switch (static_cast<reverse_command>(index)) {
        case reverse_command::reverse: out = "Reverse"; break;
        case reverse_command::reverse_in_place: out = "Reverse in place"; break;
        default: out.reset(); break;
        }
    }

    bool get_item_description(unsigned index, pfc::string_base& out) override {
        switch (static_cast<reverse_command>(index)) {
        case reverse_command::reverse:
            out = "Reverse the selected tracks using the configured playlist destination, "
                  "or restore original tracks for already reversed entries.";
            return true;
        case reverse_command::reverse_in_place:
            out = "Reverse the selected tracks in the current playlist, "
                  "or use the dedicated playlist if in-place replacement is not possible.";
            return true;
        default:
            return false;
        }
    }

    bool context_get_display(unsigned index, metadb_handle_list_cref tracks,
                             pfc::string_base& out, unsigned& flags,
                             const GUID&) override {
        if (index >= get_num_items() || tracks.get_count() == 0) return false;
        get_item_name(index, out);
        flags = 0;
        // Never open files on the UI thread while constructing the menu.
        // Fail the whole selection rather than silently dropping tracks.
        for (const auto& track : tracks) {
            if (!track || !can_toggle_location(track->get_path(), track->get_subsong_index())) {
                flags = FLAG_DISABLED_GRAYED;
                break;
            }
        }
        return true;
    }

    void context_command(unsigned index, metadb_handle_list_cref tracks,
                         const GUID& caller) override {
        if (index >= get_num_items() || tracks.get_count() == 0) return;

        try {
            // Validate and create every destination handle before creating a
            // playlist. Snapshot the setting once and preserve duplicates and IDs.
            metadb_handle_list targets;
            auto db = metadb::get();
            const auto count = tracks.get_count();
            const bool reverse_order = get_reverse_playlist_order();
            for (std::size_t i = 0; i < count; ++i) {
                const auto track = tracks.get_item(playlist_source_index(i, count, reverse_order));
                if (!track || !can_toggle_location(track->get_path(), track->get_subsong_index())) {
                    throw std::invalid_argument(
                        "All selected tracks must be local or network files, HTTP/HTTPS file URLs or Reverse Player entries");
                }
                const auto location = toggle_reverse_location(
                    track->get_path(), track->get_subsong_index());
                auto target = db->handle_create(location.path.c_str(), location.subsong);
                if (!target) {
                    throw std::runtime_error("Could not create a Reverse Player track");
                }
                targets.add_item(target);
            }

            // The explicit in-place command only replaces when the caller,
            // selection and playlist are verified. Otherwise it appends to
            // the dedicated destination, regardless of the Reverse setting.
            auto playlists = playlist_manager_v5::get();
            const auto plan = plan_reverse_command(
                static_cast<reverse_command>(index), get_playlist_destination_mode());
            if (!plan.try_in_place ||
                !try_replace_current_selection(*playlists, tracks, targets, caller)) {
                const auto destination = choose_destination(*playlists, plan.insertion_destination);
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
            }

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

// Play reverse uses a separate main-menu and keyboard-only context command.
// Neither shares an ID with the two existing playlist-editing commands.
constexpr GUID play_reverse_main_guid = {0x5c5308f2, 0x5e52, 0x4b4a, {0x92, 0xa6, 0x55, 0xe7, 0xaa, 0xa5, 0xa0, 0xcc}};
constexpr GUID play_reverse_context_guid = {0xe309583c, 0xa8ee, 0x4a94, {0x83, 0x19, 0x5e, 0x9c, 0xac, 0x38, 0x75, 0xd7}};
constexpr char play_reverse_name[] = "Play reverse";

// For an explicit context selection, one handle is always unambiguous.
// A multi-selection must be verified against the active playlist rows;
// only then can its focused selected slot identify the intended track.
metadb_handle_ptr context_playback_target(playlist_manager& playlists,
                                         metadb_handle_list_cref tracks,
                                         const GUID& caller) {
    if (tracks.get_count() == 0) return {};
    if (tracks.get_count() == 1) return tracks.get_item(0);
    if (!is_active_playlist_selection(caller)) return {};

    const auto index = playlists.get_active_playlist();
    if (index >= playlists.get_playlist_count()) return {};
    const auto positions = match_playlist_selection(
        playlists.playlist_get_item_count(index), tracks.get_count(),
        [&](auto&& visit) {
            playlists.playlist_enum_items(index,
                [&](t_size position, const metadb_handle_ptr& item, bool selected) {
                    return !selected || visit(position, item);
                }, bit_array_true());
        },
        [&](std::size_t i, const metadb_handle_ptr& item) {
            return item == tracks.get_item(i);
        });
    if (!positions) return {};
    const auto selected = playback_selection_index(*positions, playlists.playlist_get_focus_item(index));
    return selected ? tracks.get_item(*selected) : metadb_handle_ptr{};
}

// Playback menu action always uses the active playlist, not the current
// transport's remembered playing track. When nothing is selected, a valid
// focused row is itself an explicit indication of a track.
metadb_handle_ptr main_playback_target(playlist_manager& playlists) {
    const auto index = playlists.get_active_playlist();
    if (index >= playlists.get_playlist_count()) return {};
    metadb_handle_list selected;
    playlists.playlist_get_selected_items(index, selected);
    if (selected.get_count() != 0) {
        return context_playback_target(playlists, selected,
            contextmenu_item::caller_active_playlist_selection);
    }
    const auto focus = playlists.playlist_get_focus_item(index);
    if (focus >= playlists.playlist_get_item_count(index)) return {};
    metadb_handle_ptr track;
    return playlists.playlist_get_item_handle(track, index, focus) ? track : metadb_handle_ptr{};
}

bool can_play_reverse(const metadb_handle_ptr& source) {
    return source && can_toggle_location(source->get_path(), source->get_subsong_index());
}

// One-shot playback uses exactly the same virtual handle as Reverse does,
// but never inserts it into (or replaces an item on) any playlist.
void play_reverse_track(playlist_manager& playlists, const metadb_handle_ptr& source) {
    if (!source) {
        throw std::invalid_argument("Play reverse requires a selected track or a focused selected track");
    }
    static bool preparing = false;
    if (preparing) throw std::runtime_error("Play reverse is already preparing playback");
    struct preparation_guard {
        bool& active;
        explicit preparation_guard(bool& flag) : active(flag) { active = true; }
        ~preparation_guard() { active = false; }
    } guard(preparing);
    const auto location = toggle_reverse_location(source->get_path(), source->get_subsong_index());
    auto target = metadb::get()->handle_create(location.path.c_str(), location.subsong);
    if (!target) throw std::runtime_error("Could not create a Reverse Player track");
    auto playback = playback_control::get();

    // Keep playlist-backed entries backed by their exact original rows.
    // Standalone handles must remain standalone (including the virtual target).
    const t_playback_queue_item temporary{target, SIZE_MAX, SIZE_MAX};
    const auto can_add = [&](const t_playback_queue_item& entry) {
        if (!entry.m_handle) return false;
        if (entry.m_playlist == SIZE_MAX && entry.m_item == SIZE_MAX) return true;
        if (entry.m_playlist >= playlists.get_playlist_count() ||
            entry.m_item >= playlists.playlist_get_item_count(entry.m_playlist)) return false;
        metadb_handle_ptr handle;
        return playlists.playlist_get_item_handle(handle, entry.m_playlist, entry.m_item) &&
            handle == entry.m_handle;
    };
    start_one_shot_reverse(temporary,
        [&] {
            pfc::list_t<t_playback_queue_item> queue;
            playlists.queue_get_contents(queue);
            std::vector<t_playback_queue_item> result;
            result.reserve(queue.get_count());
            for (std::size_t i = 0; i < queue.get_count(); ++i) {
                auto entry = queue[i];
                // No playlist means no meaningful row index. Normalize the
                // unused field instead of relying on its core-specific value.
                if (entry.m_playlist == SIZE_MAX) entry.m_item = SIZE_MAX;
                result.push_back(entry);
            }
            return result;
        },
        can_add,
        [&](const t_playback_queue_item& entry) {
            if (entry.m_playlist == SIZE_MAX) playlists.queue_add_item(entry.m_handle);
            else playlists.queue_add_item_playlist(entry.m_playlist, entry.m_item);
        },
        [&](std::size_t index) { playlists.queue_remove_mask(pfc::bit_array_one(index)); },
        [&] { playback->start(playback_control::track_command_next, false); });
}

class play_reverse_mainmenu : public mainmenu_commands {
public:
    t_uint32 get_command_count() override { return 1; }
    GUID get_command(t_uint32) override { return play_reverse_main_guid; }
    GUID get_parent() override { return mainmenu_groups::playback_controls; }

    void get_name(t_uint32, pfc::string_base& out) override { out = play_reverse_name; }
    bool get_description(t_uint32, pfc::string_base& out) override {
        out = "Play the indicated track in reverse without modifying any playlist.";
        return true;
    }

    bool get_display(t_uint32 index, pfc::string_base& out, t_uint32& flags) override {
        if (index != 0) return false;
        get_name(index, out);
        flags = flag_disabled;
        try {
            if (can_play_reverse(main_playback_target(*playlist_manager::get()))) flags = 0;
        } catch (...) {
            // Menu creation must not fail because the selection is unavailable.
        }
        return true;
    }

    void execute(t_uint32 index, service_ptr_t<service_base>) override {
        if (index != 0) return;
        try {
            auto playlists = playlist_manager::get();
            play_reverse_track(*playlists, main_playback_target(*playlists));
        } catch (const std::exception& e) {
            popup_message::g_complain("Reverse Player", e);
        }
    }
};

class play_reverse_shortcut : public contextmenu_item_simple {
public:
    unsigned get_num_items() override { return 1; }
    GUID get_parent() override { return reverse_menu_group_guid; }
    GUID get_item_guid(unsigned) override { return play_reverse_context_guid; }
    // SDK: FORCE_OFF commands are only available in Keyboard Shortcuts.
    t_enabled_state get_enabled_state(unsigned) override { return FORCE_OFF; }

    void get_item_name(unsigned, pfc::string_base& out) override { out = play_reverse_name; }
    bool get_item_description(unsigned, pfc::string_base& out) override {
        out = "Play the indicated track in reverse without modifying any playlist.";
        return true;
    }

    bool context_get_display(unsigned index, metadb_handle_list_cref tracks,
                             pfc::string_base& out, unsigned& flags,
                             const GUID& caller) override {
        if (index != 0 || tracks.get_count() == 0) return false;
        get_item_name(index, out);
        flags = FLAG_DISABLED_GRAYED;
        try {
            if (can_play_reverse(context_playback_target(*playlist_manager::get(), tracks, caller))) {
                flags = 0;
            }
        } catch (...) {
            // Treat an unavailable or unverified selection as disabled.
        }
        return true;
    }

    void context_command(unsigned index, metadb_handle_list_cref tracks,
                         const GUID& caller) override {
        if (index != 0 || tracks.get_count() == 0) return;
        try {
            auto playlists = playlist_manager::get();
            play_reverse_track(*playlists, context_playback_target(*playlists, tracks, caller));
        } catch (const std::exception& e) {
            popup_message::g_complain("Reverse Player", e);
        }
    }
};

static mainmenu_commands_factory_t<play_reverse_mainmenu> play_reverse_mainmenu_factory;
static contextmenu_item_factory_t<play_reverse_shortcut> play_reverse_shortcut_factory;


} // namespace
} // namespace foo_reverser

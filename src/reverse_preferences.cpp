#include "reverse_preferences.h"
#include "reverse_path.h"

#include <foobar2000/SDK/foobar2000-lite.h>
#include <foobar2000/SDK/configStore.h>
#ifdef _WIN32
#include "reverse_preferences_resource.h"
#include <foobar2000/SDK/coreDarkMode.h>
#include <foobar2000/SDK/preferences_page.h>
#endif

namespace foo_reverser {
namespace {

// Keep exactly the same named configStore key as the previous Advanced
// Preferences checkbox, so existing profiles retain their value.
constexpr char reverse_order_key[] = "foo_reverser.reverse_playlist_order";
constexpr char destination_mode_key[] = "foo_reverser.playlist_destination_mode";
constexpr char new_name_key[] = "foo_reverser.new_playlist_name";
constexpr char dedicated_name_key[] = "foo_reverser.dedicated_playlist_name";
} // namespace

void set_reverse_playlist_order(bool value) {
    fb2k::configStore::get()->setConfigBool(reverse_order_key, value);
}

void set_playlist_destination_mode(playlist_destination_mode value) {
    fb2k::configStore::get()->setConfigInt(destination_mode_key, static_cast<std::int64_t>(value));
}

void set_new_playlist_name(const std::string& value) {
    fb2k::configStore::get()->setConfigString(new_name_key, value.c_str());
}

void set_dedicated_playlist_name(const std::string& value) {
    fb2k::configStore::get()->setConfigString(dedicated_name_key, value.c_str());
}

#ifdef _WIN32
namespace {
constexpr GUID preferences_page_guid = {
    0x10cc99c7, 0xe845, 0x4831, {0xa2, 0xa7, 0x04, 0x16, 0x34, 0x90, 0x3b, 0x27}};

class reverse_preferences_instance : public preferences_page_instance {
public:
    reverse_preferences_instance(HWND parent, preferences_page_callback::ptr callback)
        : callback_(std::move(callback)), pending_order_(get_reverse_playlist_order()),
          pending_destination_(get_playlist_destination_mode()),
          pending_names_(get_playlist_names()) {
        const auto created = CreateDialogParamW(core_api::get_my_instance(),
            MAKEINTRESOURCEW(IDD_REVERSE_PREFERENCES), parent, dialog_proc,
            reinterpret_cast<LPARAM>(this));
        if (created == nullptr) {
            throw std::runtime_error("Could not create Reverse Player preferences");
        }
        // If a core dark-mode hook fails, release the native window before
        // the failed service construction unwinds.
        try {
            dark_mode_.AddDialogWithControls(window_);
        } catch (...) {
            DestroyWindow(window_);
            throw;
        }
    }

    ~reverse_preferences_instance() {
        // The preferences host normally destroys the window first.
        if (window_ != nullptr) DestroyWindow(window_);
    }

    t_uint32 get_state() override {
        t_uint32 state = preferences_state::resettable | preferences_state::dark_mode_supported;
        if (pending_order_ != get_reverse_playlist_order() ||
            pending_destination_ != get_playlist_destination_mode() ||
            pending_names_ != get_playlist_names()) state |= preferences_state::changed;
        return state;
    }

    HWND get_wnd() override { return window_; }

    void apply() override {
        pending_names_.normalize();
        {
            // Commit the changed settings together.
            const auto transaction = fb2k::configStore::get()->acquireTransactionScope();
            if (pending_order_ != get_reverse_playlist_order()) set_reverse_playlist_order(pending_order_);
            if (pending_destination_ != get_playlist_destination_mode()) {
                set_playlist_destination_mode(pending_destination_);
            }
            const auto applied_names = get_playlist_names();
            if (pending_names_.new_playlist != applied_names.new_playlist) {
                set_new_playlist_name(pending_names_.new_playlist);
            }
            if (pending_names_.dedicated_playlist != applied_names.dedicated_playlist) {
                set_dedicated_playlist_name(pending_names_.dedicated_playlist);
            }
        }
        // Show the actual applied names if the user left either one blank.
        update_controls();
        notify_state_changed();
    }

    void reset() override {
        // Reset changes pending controls only; the user can still Cancel.
        pending_order_ = default_reverse_playlist_order;
        pending_destination_ = default_playlist_destination_mode;
        pending_names_ = {};
        update_controls();
        notify_state_changed();
    }

private:
    void update_controls() {
        if (window_ == nullptr) return;
        // Programmatic text changes send EN_CHANGE synchronously, including
        // during WM_INITDIALOG before this service is fully constructed.
        const pfc::vartoggle_t<bool> guard(updating_controls_, true);
        CheckDlgButton(window_, IDC_REVERSE_PLAYLIST_ORDER,
            pending_order_ ? BST_CHECKED : BST_UNCHECKED);
        CheckRadioButton(window_, IDC_DESTINATION_CREATE_NEW, IDC_DESTINATION_APPEND,
            pending_destination_ == playlist_destination_mode::append_dedicated
                ? IDC_DESTINATION_APPEND : IDC_DESTINATION_CREATE_NEW);
        uSetDlgItemText(window_, IDC_NEW_NAME, pending_names_.new_playlist.c_str());
        uSetDlgItemText(window_, IDC_DEDICATED_NAME, pending_names_.dedicated_playlist.c_str());
    }

    void notify_state_changed() const {
        const auto callback = callback_;
        callback->on_state_changed();
    }

    static INT_PTR CALLBACK dialog_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_INITDIALOG) {
            auto* self = reinterpret_cast<reverse_preferences_instance*>(lparam);
            SetWindowLongPtrW(window, DWLP_USER, reinterpret_cast<LONG_PTR>(self));
            self->window_ = window;
            self->update_controls();
            return TRUE; // Let the host assign initial keyboard focus normally.
        }

        auto* self = reinterpret_cast<reverse_preferences_instance*>(
            GetWindowLongPtrW(window, DWLP_USER));
        if (self == nullptr) return FALSE;

        if (message == WM_COMMAND && !self->updating_controls_ && lparam != 0) {
            const auto id = LOWORD(wparam);
            const auto notification = HIWORD(wparam);
            if ((id == IDC_NEW_NAME || id == IDC_DEDICATED_NAME) && notification == EN_CHANGE &&
                reinterpret_cast<HWND>(lparam) == GetDlgItem(window, id)) {
                const preferences_page_instance::ptr keepalive(self);
                const auto text = uGetDlgItemText(window, id);
                auto& name = id == IDC_NEW_NAME ? self->pending_names_.new_playlist
                                               : self->pending_names_.dedicated_playlist;
                name = text.c_str();
                self->notify_state_changed();
                return TRUE;
            }
            if (notification != BN_CLICKED) return FALSE;
            if (reinterpret_cast<HWND>(lparam) == GetDlgItem(window, id) &&
                (id == IDC_REVERSE_PLAYLIST_ORDER || id == IDC_DESTINATION_CREATE_NEW ||
                 id == IDC_DESTINATION_APPEND)) {
                // Hold the service alive while the host responds to the notification.
                const preferences_page_instance::ptr keepalive(self);
                if (id == IDC_REVERSE_PLAYLIST_ORDER) {
                    self->pending_order_ = IsDlgButtonChecked(window, id) == BST_CHECKED;
                } else {
                    self->pending_destination_ = id == IDC_DESTINATION_APPEND
                        ? playlist_destination_mode::append_dedicated
                        : playlist_destination_mode::create_new;
                }
                self->notify_state_changed();
                return TRUE;
            }
        }

        if (message == WM_NCDESTROY) {
            self->window_ = nullptr;
            SetWindowLongPtrW(window, DWLP_USER, 0);
        }
        return FALSE;
    }

    const preferences_page_callback::ptr callback_;
    bool pending_order_;
    playlist_destination_mode pending_destination_;
    playlist_name_settings pending_names_;
    bool updating_controls_ = false;
    HWND window_ = nullptr;
    fb2k::CCoreDarkModeHooks dark_mode_;
};

class reverse_preferences_page : public preferences_page_v3 {
public:
    const char* get_name() override { return "Reverse Player"; }
    GUID get_guid() override { return preferences_page_guid; }
    GUID get_parent_guid() override { return guid_tools; }

    preferences_page_instance::ptr instantiate(HWND parent,
                                               preferences_page_callback::ptr callback) override {
        return fb2k::service_new<reverse_preferences_instance>(parent, std::move(callback));
    }
};

static preferences_page_factory_t<reverse_preferences_page> reverse_preferences_factory;

} // namespace
#endif

bool get_reverse_playlist_order() {
    return fb2k::configStore::get()->getConfigBool(reverse_order_key, default_reverse_playlist_order);
}

playlist_destination_mode get_playlist_destination_mode() {
    return playlist_destination_mode_from_config(
        fb2k::configStore::get()->getConfigInt(destination_mode_key,
            static_cast<std::int64_t>(default_playlist_destination_mode)));
}

playlist_name_settings get_playlist_names() {
    const auto config = fb2k::configStore::get();
    const auto new_name = config->getConfigString(new_name_key, default_new_playlist_name);
    const auto dedicated_name = config->getConfigString(dedicated_name_key,
        default_dedicated_playlist_name);
    return {normalize_new_playlist_name(new_name->c_str()),
            normalize_dedicated_playlist_name(dedicated_name->c_str())};
}

} // namespace foo_reverser

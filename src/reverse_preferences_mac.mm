#import <Cocoa/Cocoa.h>

#include "reverse_preferences.h"
#include "reverse_path.h"
#include <foobar2000/SDK/foobar2000-lite.h>
#include <foobar2000/SDK/commonObjects-Apple.h>
#include <foobar2000/SDK/configStore.h>
#include <foobar2000/SDK/preferences_page.h>
#include <foobar2000/SDK/popup_message.h>

using namespace foo_reverser;

namespace {
NSString* as_string(const std::string& value) {
    return [[NSString alloc] initWithBytes:value.data() length:value.size()
                                  encoding:NSUTF8StringEncoding] ?: @"Reversed";
}

std::string as_utf8(NSString* value) {
    NSData* bytes = [value dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:NO];
    if (!bytes) throw std::runtime_error("Invalid UTF-8 playlist name");
    // Use the byte buffer and its real length, not strlen on user input.
    // configStore strings are NUL-terminated, so never silently truncate.
    std::string result;
    if (bytes.length > 0) result.assign(static_cast<const char*>(bytes.bytes), bytes.length);
    if (result.find('\0') != std::string::npos) throw std::runtime_error("Invalid playlist name");
    return result;
}

void warn_preferences() noexcept {
    try { popup_message::g_show("Could not save Reverse Player preferences.", "Reverse Player"); }
    catch (...) {}
}
}

// A component-specific Objective-C runtime name, as required for loadable
// bundles. Native Cocoa controls expose their own VoiceOver roles.
@interface DJGracoReversePlayerPreferences : NSViewController <NSTextFieldDelegate>
@end

@implementation DJGracoReversePlayerPreferences {
    NSPopUpButton* _destination;
    NSTextField* _newName;
    NSTextField* _dedicatedName;
    NSButton* _reverseOrder;
    NSButton* _reset;
    BOOL _refreshing;
}

- (instancetype)init {
    return [super initWithNibName:nil bundle:nil];
}

- (void)loadView {
    NSView* view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 480, 290)];
    NSStackView* stack = [[NSStackView alloc] init];
    stack.orientation = NSUserInterfaceLayoutOrientationVertical;
    stack.alignment = NSLayoutAttributeLeading;
    stack.spacing = 8;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [view addSubview:stack];

    NSTextField* destinationLabel = [NSTextField labelWithString:@"Playlist destination"];
    _destination = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [_destination addItemsWithTitles:@[@"Create a new playlist", @"Append to a dedicated playlist"]];
    [_destination setAccessibilityLabel:@"Playlist destination"];
    _destination.target = self;
    _destination.action = @selector(saveDestination:);

    NSTextField* newLabel = [NSTextField labelWithString:@"New playlist name"];
    _newName = [[NSTextField alloc] init];
    [_newName setAccessibilityLabel:@"New playlist name"];
    _newName.delegate = self;

    NSTextField* dedicatedLabel = [NSTextField labelWithString:@"Dedicated playlist name"];
    _dedicatedName = [[NSTextField alloc] init];
    [_dedicatedName setAccessibilityLabel:@"Dedicated playlist name"];
    _dedicatedName.delegate = self;

    _reverseOrder = [NSButton checkboxWithTitle:@"Reverse track order"
                                        target:self action:@selector(saveOrder:)];
    _reset = [NSButton buttonWithTitle:@"Reset to defaults" target:self action:@selector(resetSettings:)];

    for (NSView* control in @[destinationLabel, _destination, newLabel, _newName,
         dedicatedLabel, _dedicatedName, _reverseOrder, _reset]) {
        [stack addArrangedSubview:control];
    }
    [_newName.widthAnchor constraintEqualToAnchor:stack.widthAnchor].active = YES;
    [_dedicatedName.widthAnchor constraintEqualToAnchor:stack.widthAnchor].active = YES;
    [NSLayoutConstraint activateConstraints:@[
        [stack.leadingAnchor constraintEqualToAnchor:view.leadingAnchor constant:20],
        [stack.trailingAnchor constraintEqualToAnchor:view.trailingAnchor constant:-20],
        [stack.topAnchor constraintEqualToAnchor:view.topAnchor constant:16],
        [stack.bottomAnchor constraintLessThanOrEqualToAnchor:view.bottomAnchor constant:-16]
    ]];

    // Explicit, predictable native keyboard order; both names remain editable.
    _destination.nextKeyView = _newName;
    _newName.nextKeyView = _dedicatedName;
    _dedicatedName.nextKeyView = _reverseOrder;
    _reverseOrder.nextKeyView = _reset;
    self.view = view;
    [self refreshControls];
}

- (void)refreshControls {
    _refreshing = YES;
    try {
        const auto names = get_playlist_names();
        [_destination selectItemAtIndex:get_playlist_destination_mode() == playlist_destination_mode::append_dedicated ? 1 : 0];
        _newName.stringValue = as_string(names.new_playlist);
        _dedicatedName.stringValue = as_string(names.dedicated_playlist);
        _reverseOrder.state = get_reverse_playlist_order() ? NSControlStateValueOn : NSControlStateValueOff;
    } catch (...) {
        warn_preferences();
    }
    _refreshing = NO;
}

// The Mac SDK preference-page interface is an NSViewController (no
// Windows Apply/Cancel callback). As in the SDK sample, edits apply directly.
- (void)saveDestination:(id)sender {
    (void)sender;
    try {
        set_playlist_destination_mode(_destination.indexOfSelectedItem == 1
            ? playlist_destination_mode::append_dedicated : playlist_destination_mode::create_new);
    } catch (...) { warn_preferences(); [self refreshControls]; }
}

- (void)saveOrder:(id)sender {
    (void)sender;
    try { set_reverse_playlist_order(_reverseOrder.state == NSControlStateValueOn); }
    catch (...) { warn_preferences(); [self refreshControls]; }
}

- (void)controlTextDidChange:(NSNotification*)notification {
    if (_refreshing) return;
    try {
        if (notification.object == _newName)
            set_new_playlist_name(normalize_new_playlist_name(as_utf8(_newName.stringValue)));
        else if (notification.object == _dedicatedName)
            set_dedicated_playlist_name(normalize_dedicated_playlist_name(as_utf8(_dedicatedName.stringValue)));
    } catch (...) { warn_preferences(); [self refreshControls]; }
}

- (void)controlTextDidEndEditing:(NSNotification*)notification {
    if (_refreshing) return;
    [self controlTextDidChange:notification];
    // Present the effective default for a blank name after editing ends.
    [self refreshControls];
}

- (void)resetSettings:(id)sender {
    (void)sender;
    // Finish the active field edit before replacing the persisted values.
    if (self.view.window && ![self.view.window makeFirstResponder:_reset]) return;
    try {
        const auto transaction = fb2k::configStore::get()->acquireTransactionScope();
        set_reverse_playlist_order(default_reverse_playlist_order);
        set_playlist_destination_mode(default_playlist_destination_mode);
        set_new_playlist_name(default_new_playlist_name);
        set_dedicated_playlist_name(default_dedicated_playlist_name);
    } catch (...) { warn_preferences(); }
    [self refreshControls];
}
@end

namespace {
class reverse_preferences_page_mac : public preferences_page {
public:
    service_ptr instantiate() override {
        return fb2k::wrapNSObject([DJGracoReversePlayerPreferences new]);
    }
    const char* get_name() override { return "Reverse Player"; }
    GUID get_guid() override {
        return {0x10cc99c7, 0xe845, 0x4831, {0xa2, 0xa7, 0x04, 0x16, 0x34, 0x90, 0x3b, 0x27}};
    }
    GUID get_parent_guid() override { return guid_tools; }
};
static preferences_page_factory_t<reverse_preferences_page_mac> reverse_preferences_factory;
}

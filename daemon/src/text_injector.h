#pragma once

#include <string>

namespace saxon {

// Types text straight into whichever application is in the foreground, using
// Quartz's Unicode keyboard events.
//
// This is deliberately not built on the clipboard. The clipboard path waits for
// a complete transcription and pastes it, which is exactly right when there is
// one finished block of text. Streaming has to place characters as they are
// recognised, repeatedly and into a document the user is still editing, and a
// shared clipboard cannot do that: each paste would replace what the user had
// pasted before and clobber their undo history.
class TextInjector {
public:
    struct PermissionStatus {
        bool available = false;
        std::string authorization = "unsupported";
        std::string executable_path;
        bool accessibility_trusted = false;
        bool event_posting_preflight = false;
    };
    static PermissionStatus permissionStatus();
    // Whether this process is currently allowed to post events to other
    // applications. False means Accessibility has not been granted to the daemon
    // yet. `reason` is filled in with something worth showing the user.
    static bool isAvailable(std::string* reason = nullptr);

    // Show the system's "grant Accessibility access" prompt. Only ever called
    // from an explicit user action, because the prompt itself is modal and
    // asking for permission without being asked is hostile.
    static void requestPermission();

    // Insert `text` at the insertion point of the focused application.
    //
    // Text arrives as UTF-8 and is sent as Unicode, so accents, punctuation
    // outside the ASCII range, and emoji go through as themselves rather than
    // being reconstructed from physical keycodes on the current layout. Returns
    // false and fills `error` when the events could not be posted.
    static bool typeText(const std::string& text, std::string* error = nullptr);

    // Characters a single keyboard event can carry. macOS accepts a short string
    // per event, so longer text is split across several events rather than
    // truncated.
    static constexpr size_t kMaxCharactersPerEvent = 20;
};

}

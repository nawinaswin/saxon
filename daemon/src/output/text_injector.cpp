#include "output/text_injector.h"

#include <cstddef>
#include <vector>

#ifdef __APPLE__
#include <ApplicationServices/ApplicationServices.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <mach-o/dyld.h>
#endif

namespace saxon {

#ifdef __APPLE__

namespace {

// Decode UTF-8 one codepoint at a time. Whisper output is UTF-8 but can hold
// anything the model produced, so malformed bytes become U+FFFD and only the
// offending lead byte is skipped, leaving valid text that follows untouched.
std::vector<uint32_t> decodeUtf8(const std::string& text) {
    std::vector<uint32_t> points;
    points.reserve(text.size());

    size_t i = 0;
    while (i < text.size()) {
        unsigned char lead = static_cast<unsigned char>(text[i]);
        uint32_t point;
        size_t extra;

        if (lead < 0x80) {
            point = lead;
            extra = 0;
        } else if ((lead & 0xe0) == 0xc0) {
            point = lead & 0x1fu;
            extra = 1;
        } else if ((lead & 0xf0) == 0xe0) {
            point = lead & 0x0fu;
            extra = 2;
        } else if ((lead & 0xf8) == 0xf0) {
            point = lead & 0x07u;
            extra = 3;
        } else {
            points.push_back(0xfffd);
            ++i;
            continue;
        }

        bool valid = i + extra < text.size();
        for (size_t n = 1; valid && n <= extra; ++n) {
            unsigned char next = static_cast<unsigned char>(text[i + n]);
            if ((next & 0xc0) != 0x80) {
                valid = false;
                break;
            }
            point = (point << 6) | (next & 0x3fu);
        }
        // Values outside Unicode, and the surrogate range, cannot be encoded as
        // UTF-16 and would produce an event macOS discards.
        if (valid && (point > 0x10ffff || (point >= 0xd800 && point <= 0xdfff))) {
            valid = false;
        }

        if (!valid) {
            points.push_back(0xfffd);
            ++i;
            continue;
        }
        points.push_back(point);
        i += extra + 1;
    }
    return points;
}

} // namespace

TextInjector::PermissionStatus TextInjector::permissionStatus() {
    PermissionStatus status;
    const auto access = IOHIDCheckAccess(kIOHIDRequestTypePostEvent);
    status.available = access == kIOHIDAccessTypeGranted;
    status.authorization = status.available ? "granted" :
        access == kIOHIDAccessTypeDenied ? "denied" : "unknown";
    // Diagnostic values only: these APIs can cache a stale TCC verdict for the
    // lifetime of a process. Never combine them with the live verdict using OR.
    status.accessibility_trusted = AXIsProcessTrusted();
    status.event_posting_preflight = CGPreflightPostEventAccess();
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> path(size);
    if (size > 0 && _NSGetExecutablePath(path.data(), &size) == 0) {
        status.executable_path = path.data();
    }
    return status;
}

bool TextInjector::isAvailable(std::string* reason) {
    if (reason) reason->clear();
    // Read the live TCC verdict. CGPreflightPostEventAccess and AX trust can
    // retain their old value after a Settings change on recent macOS releases.
    if (IOHIDCheckAccess(kIOHIDRequestTypePostEvent) == kIOHIDAccessTypeGranted) return true;
    if (reason) {
        *reason =
            "macOS has not authorized the running Saxon Engine to send keystrokes. "
            "In Privacy & Security, enable the current Saxon Engine app under "
            "Device Control and Data Access (Accessibility on earlier macOS versions). "
            "If its row is already enabled after an engine rebuild, remove the old "
            "entry and add the current Saxon Engine app; development builds use "
            "ad-hoc code identities.";
    }
    return false;
}

void TextInjector::requestPermission() {
    // Keep the user-triggered request aligned with the Core Graphics API used
    // by the working event-tap probe. The system prompt is asynchronous, so
    // status continues checking after this call returns.
    if (isAvailable()) return;
    if (!CGPreflightPostEventAccess()) CGRequestPostEventAccess();
}

bool TextInjector::typeText(const std::string& text, std::string* error) {
    if (text.empty()) return true;

    std::string reason;
    if (!isAvailable(&reason)) {
        if (error) *error = reason;
        return false;
    }

    std::vector<uint32_t> points = decodeUtf8(text);

    size_t index = 0;
    while (index < points.size()) {
        UniChar buffer[kMaxCharactersPerEvent * 2];
        size_t units = 0;
        // Room is reserved in pairs so a codepoint needing a surrogate pair is
        // never split across two events.
        while (index < points.size() && units + 2 <= kMaxCharactersPerEvent * 2) {
            uint32_t point = points[index++];
            if (point >= 0x10000) {
                uint32_t adjusted = point - 0x10000;
                buffer[units++] = static_cast<UniChar>(0xd800 + (adjusted >> 10));
                buffer[units++] = static_cast<UniChar>(0xdc00 + (adjusted & 0x3ff));
            } else {
                buffer[units++] = static_cast<UniChar>(point);
            }
        }
        if (units == 0) break;

        // The key code is not what lands the character: the Unicode string set on
        // the event is. Key code 0 is deliberate, so no physical keycode table has
        // to be kept in step with the keyboard layout the user is on.
        CGEventRef down = CGEventCreateKeyboardEvent(nullptr, 0, true);
        if (!down) {
            if (error) *error = "The text could not be prepared for typing";
            return false;
        }
        CGEventKeyboardSetUnicodeString(down, static_cast<UniCharCount>(units), buffer);

        CGEventRef up = CGEventCreateKeyboardEvent(nullptr, 0, false);
        if (up) {
            CGEventKeyboardSetUnicodeString(up, static_cast<UniCharCount>(units), buffer);
        }

        CGEventPost(kCGHIDEventTap, down);
        if (up) CGEventPost(kCGHIDEventTap, up);
        CFRelease(down);
        if (up) CFRelease(up);
    }

    return true;
}

#else

TextInjector::PermissionStatus TextInjector::permissionStatus() { return {}; }

// Non-Apple builds have no event injection. Refusing loudly keeps a build that
// somehow reached stream mode from appearing to work while typing nothing.
bool TextInjector::isAvailable(std::string* reason) {
    if (reason) *reason = "Streaming transcription is only available on macOS";
    return false;
}

void TextInjector::requestPermission() {}

bool TextInjector::typeText(const std::string& text, std::string* error) {
    if (error) *error = "Streaming transcription is only available on macOS";
    return false;
}

#endif

}

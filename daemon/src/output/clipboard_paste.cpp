#include "output/text_injector.h"

#ifdef __APPLE__
#include <ApplicationServices/ApplicationServices.h>
#endif

namespace saxon {

bool TextInjector::pasteClipboard(std::string* error) {
#ifdef __APPLE__
    std::string reason;
    if (!isAvailable(&reason)) {
        if (error) *error = reason;
        return false;
    }

    // macOS maps Command+V to the ANSI V key code across keyboard layouts.
    constexpr CGKeyCode kPasteKeyCode = 9;
    CGEventRef down = CGEventCreateKeyboardEvent(nullptr, kPasteKeyCode, true);
    CGEventRef up = CGEventCreateKeyboardEvent(nullptr, kPasteKeyCode, false);
    if (!down || !up) {
        if (down) CFRelease(down);
        if (up) CFRelease(up);
        if (error) *error = "The paste shortcut could not be prepared";
        return false;
    }

    CGEventSetFlags(down, kCGEventFlagMaskCommand);
    CGEventSetFlags(up, kCGEventFlagMaskCommand);
    CGEventPost(kCGHIDEventTap, down);
    CGEventPost(kCGHIDEventTap, up);
    CFRelease(down);
    CFRelease(up);
    return true;
#else
    if (error) *error = "Automatic paste is only available on macOS";
    return false;
#endif
}

} // namespace saxon

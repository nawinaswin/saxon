#include "output/text_injector.h"
#include <ApplicationServices/ApplicationServices.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <cassert>
#include <iostream>

// Override only permission APIs. No test calls typeText or changes OS grants.
namespace {
IOHIDAccessType liveAccess = kIOHIDAccessTypeUnknown;
bool cachedAccess = false;
int requests = 0;
}
extern "C" IOHIDAccessType IOHIDCheckAccess(IOHIDRequestType type) {
    assert(type == kIOHIDRequestTypePostEvent);
    return liveAccess;
}
extern "C" bool CGRequestPostEventAccess(void) {
    ++requests;
    return false;
}
extern "C" bool CGPreflightPostEventAccess() { return cachedAccess; }
extern "C" Boolean AXIsProcessTrusted() { return cachedAccess; }

int main() {
    using saxon::TextInjector;
    std::string reason;
    // Grant observed while the cached checks still say no.
    liveAccess = kIOHIDAccessTypeGranted;
    assert(TextInjector::isAvailable(&reason) && reason.empty());
    auto status = TextInjector::permissionStatus();
    assert(status.available && status.authorization == "granted");
    assert(!status.event_posting_preflight && !status.accessibility_trusted);
    assert(!status.executable_path.empty());
    TextInjector::requestPermission();
    assert(requests == 0);

    // Revocation must win over cached grants too.
    cachedAccess = true;
    liveAccess = kIOHIDAccessTypeDenied;
    assert(!TextInjector::isAvailable(&reason) && !reason.empty());
    assert(!TextInjector::permissionStatus().available);
    TextInjector::requestPermission();
    assert(requests == 0); // A cached Core Graphics grant suppresses its prompt.
    cachedAccess = false;
    TextInjector::requestPermission();
    assert(requests == 1);
    liveAccess = kIOHIDAccessTypeUnknown;
    assert(!TextInjector::isAvailable());
    assert(TextInjector::permissionStatus().authorization == "unknown");
    std::cout << "Live permission checks override stale cached grants and denials\n";
}

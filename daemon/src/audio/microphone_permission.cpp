#include "audio/microphone_permission.h"

namespace saxon {
const char* microphoneAuthorizationName(MicrophoneAuthorization status) {
    switch (status) {
        case MicrophoneAuthorization::authorized: return "authorized";
        case MicrophoneAuthorization::denied: return "denied";
        case MicrophoneAuthorization::restricted: return "restricted";
        case MicrophoneAuthorization::not_determined: return "not_determined";
    }
    return "unknown";
}

bool checkMicrophonePermission(MicrophoneAuthorization status, void (*request)(), std::string& reason) {
    reason.clear();
    switch (status) {
        case MicrophoneAuthorization::authorized: return true;
        case MicrophoneAuthorization::denied:
            reason = "Microphone access is denied. Enable the Saxon engine in System Settings > Privacy & Security > Microphone, then start recording again.";
            break;
        case MicrophoneAuthorization::restricted:
            reason = "Microphone access is restricted by macOS policy. Contact the administrator of this Mac.";
            break;
        case MicrophoneAuthorization::not_determined:
            request();
            reason = "Respond to the macOS microphone permission request, then start recording again.";
            break;
    }
    return false;
}

#ifndef __APPLE__
MicrophoneAuthorization microphoneAuthorization() { return MicrophoneAuthorization::authorized; }
void requestMicrophoneAccess() {}
bool ensureMicrophoneAccess(std::string& reason) { reason.clear(); return true; }
#endif
}

#pragma once
#include <string>

namespace saxon {
enum class MicrophoneAuthorization { authorized, denied, restricted, not_determined };
MicrophoneAuthorization microphoneAuthorization(); // Silent public API query.
void requestMicrophoneAccess(); // Explicitly ask macOS before the first recording.
const char* microphoneAuthorizationName(MicrophoneAuthorization status);
bool checkMicrophonePermission(MicrophoneAuthorization status, void (*request)(), std::string& reason);
bool ensureMicrophoneAccess(std::string& reason); // Only called on explicit capture start.
}

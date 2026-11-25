#include "audio/microphone_permission.h"
#include <cassert>
#include <iostream>
namespace { int prompts = 0; void request() { ++prompts; } }
int main() {
    using namespace saxon;
    std::string reason;
    assert(checkMicrophonePermission(MicrophoneAuthorization::authorized, request, reason));
    assert(reason.empty() && prompts == 0);
    assert(!checkMicrophonePermission(MicrophoneAuthorization::denied, request, reason));
    assert(!reason.empty() && prompts == 0);
    assert(!checkMicrophonePermission(MicrophoneAuthorization::restricted, request, reason));
    assert(prompts == 0);
    assert(!checkMicrophonePermission(MicrophoneAuthorization::not_determined, request, reason));
    assert(prompts == 1);
    assert(checkMicrophonePermission(MicrophoneAuthorization::authorized, request, reason));
    assert(prompts == 1 && reason.empty());
    std::cout << "Microphone permission policy tests passed without OS prompts\n";
}

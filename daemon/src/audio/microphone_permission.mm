#include "audio/microphone_permission.h"
#import <AVFoundation/AVFoundation.h>
#include <atomic>

namespace saxon {
MicrophoneAuthorization microphoneAuthorization() {
    @autoreleasepool {
        switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]) {
            case AVAuthorizationStatusAuthorized: return MicrophoneAuthorization::authorized;
            case AVAuthorizationStatusDenied: return MicrophoneAuthorization::denied;
            case AVAuthorizationStatusRestricted: return MicrophoneAuthorization::restricted;
            case AVAuthorizationStatusNotDetermined: return MicrophoneAuthorization::not_determined;
        }
    }
    return MicrophoneAuthorization::restricted;
}

static void showMicrophonePermissionPrompt() {
    static std::atomic<bool> pending{false};
    if (pending.exchange(true)) return;
    @autoreleasepool {
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
            (void)granted;
            pending.store(false);
        }];
    }
}

void requestMicrophoneAccess() {
    if (microphoneAuthorization() == MicrophoneAuthorization::not_determined) {
        showMicrophonePermissionPrompt();
    }
}

bool ensureMicrophoneAccess(std::string& reason) {
    // Never block IPC while a person is deciding, and never prompt at launch.
    return checkMicrophonePermission(microphoneAuthorization(), requestMicrophoneAccess, reason);
}
}

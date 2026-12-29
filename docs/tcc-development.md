# Accessibility consent during development

Investigated on 2026-10-14, on macOS 27.0.1 (26A434). This is a research and
diagnostic note; no TCC reset, permission grant, certificate installation, or
application rebuild was performed during the investigation.

## What was verified locally

- The packaged engine has signing identifier `com.saxon.dev.engine`, but
  `codesign -d -r- --verbose=4` reports `Signature=adhoc`, no TeamIdentifier,
  and a designated requirement consisting of a single `cdhash`. That requirement
  identifies this build, rather than a series of builds from a stable signer.
- `scripts/build-macos.py` defaults `SAXON_SIGNING_IDENTITY` to `-`, even when
  Xcode has signing configured. The Xcode component is built with
  `CODE_SIGNING_ALLOWED=NO`; packaging signs the finished products separately.
- `security find-identity -v -p codesigning` returned zero valid identities
  in the diagnostic environment.
- The running engine's public IPC status reported `authorization: denied`,
  `accessibility_trusted: false`, and `event_posting_preflight: false`.
  Its executable is inside
  `build/dev/Saxon Dev.app/Contents/Helpers/Saxon Engine.app/Contents/MacOS/`.
- The current `InjectionStatus.permissionApplicationURL` implementation resolves
  that path to the nearest enclosing engine `.app`. The daemon's error string
  still says “Show Daemon” and “exact executable”; that guidance is inconsistent
  with the app's “Show Saxon Engine in Finder” action and bundle-based packaging.
- The actual Device Control and Data Access pane exposed both Add and Remove.
  Remove was disabled with no app selected, and enabled when an app row became
  selected. Its minus icon is at the bottom left, immediately beside plus.
  Selecting a row and toggling its permission are separate actions.

## Why rebuilding loses consent

TCC means Transparency, Consent, and Control. Keeping a bundle identifier and
path stable is useful, but does not make different ad-hoc builds the same code.
Apple explains that an ad-hoc designated requirement is tied to one version;
certificate-backed requirements can identify successive versions. Apple DTS
also confirms the resulting repeat-permission problem during development.
See [TN3127](https://developer.apple.com/documentation/technotes/tn3127-inside-code-signing-requirements/)
and [the DTS-confirmed rebuild example](https://developer.apple.com/forums/thread/819406).

This explains the current scaffolding's limit: preserving identical engine bytes
helps no-op and GUI-only builds, but a changed engine build has a new identity.
Resetting permissions after every rebuild treats the symptom.

## Development workflow

Use one Apple Development signing identity consistently for the dev profile.
Create or obtain it through Xcode's account/certificate management, then inspect
the available identities:

```sh
security find-identity -v -p codesigning
```

Quit the running development session before replacing its bundle. In the shell
used for builds, set the actual identity name or fingerprint returned above:

```sh
export SAXON_SIGNING_IDENTITY='actual certificate name or SHA-1'
make all
make run
```

Keep this setting in every development shell: `make run` also builds, and an
unset variable returns packaging to ad-hoc signing. Merely changing the Xcode
target's signing settings does not change this packaging script's choice.

Verify the finished engine:

```sh
codesign -d -r- --verbose=4 \
  'build/dev/Saxon Dev.app/Contents/Helpers/Saxon Engine.app'
```

The requirement should identify the signer and engine, rather than only a build
hash. Switching from ad-hoc to certificate signing can require a new grant.
After granting that signed build, change the engine, rebuild with the same
identity, and check the new process's permission status. This end-to-end consent
persistence test has not yet been performed on this Mac.

A persistent local self-signed **Code Signing** certificate is another local
development option to evaluate. Apple's archived guide documents how such a
certificate establishes continuity between versions. That does not make it a
Developer ID certificate or prove TCC behavior on macOS 27; Apple Development is
the preferred first test. See [Code Signing Tasks](https://developer.apple.com/library/archive/documentation/Security/Conceptual/CodeSigningGuide/Procedures/Procedures.html).

## Selecting the engine and removing old entries

In Privacy & Security → Device Control and Data Access (Accessibility on older
systems), click an old app's **name/row**, then the **minus** button at the bottom
left. Turning off the switch revokes access but is not the remove operation.

Replace `/path/to/saxon` with the path of your checkout. The intended selectable item is:

```text
/path/to/saxon/build/dev/Saxon Dev.app/Contents/Helpers/Saxon Engine.app
```

In the Add chooser, use Command-Shift-G to navigate to the containing directory:

```text
/path/to/saxon/build/dev/Saxon Dev.app/Contents/Helpers/
```

Then select **Saxon Engine.app**, not the `Contents/MacOS/saxdictationd` file.
This avoids needing to browse into the outer app package by double-clicking it.
The direct-path chooser procedure is proposed guidance; it was not completed
through a permission grant during this investigation. Apple's
[keyboard shortcut reference](https://support.apple.com/en-au/102650) documents
Command-Shift-G for Go to Folder.

If Show Saxon Engine in Finder reveals a bare executable, compare the daemon's
reported path with the path above: the source currently resolves bundled
executable paths to the owning app, but falls back to the executable for a
legacy unbundled daemon.
The executable path is intentionally more specific than the item Finder should
reveal.

Return to Saxon after changing permission to refresh its status. Neither a
checked old row nor LaunchServices registration proves that the current process
is authorized. Attribution to a main app versus its helper also depends on the
launch arrangement; embedding a binary alone does not establish that the outer
app owns every request. See [Apple DTS on responsible code](https://developer.apple.com/forums/thread/125438).

## Reset only the intended app and service

Apple supports `tccutil reset SERVICE BUNDLE_ID`. Omitting the bundle ID expands
the reset to every app for that service. For an intentional engine-only reset,
quit the development session first, then use:

```sh
tccutil reset Accessibility com.saxon.dev.engine
```

If the outer dev app also needs its own Accessibility decision reset, target it
separately:

```sh
tccutil reset Accessibility com.saxon.dev
```

The repository's existing `make reset-permissions SERVICE=Accessibility` targets
these two dev IDs after its confirmation. Exit `make run` first, since the active
session holds the workflow lock. Neither form resets another app's microphone,
screen recording, or other consent.

Apple additionally documents `PostEvent` for sending keystrokes. Saxon's engine
uses `IOHIDCheckAccess` / `IOHIDRequestAccess` with the PostEvent request type,
while the current reset wrapper does not accept `PostEvent`. For a deliberately
fresh event-posting test, the separate scoped command is:

```sh
tccutil reset PostEvent com.saxon.dev.engine
```

This is not a claim that PostEvent is the cause of the present denial or that
both services must always be reset. No reset was run to test that hypothesis.
See Apple's [reset procedure and service list](https://developer.apple.com/documentation/xcode/resetting-access-to-protected-resources-in-macos).

Resetting consent is not a guaranteed cleanup of every historical UI entry.
Legacy loose-executable entries may not belong to either current bundle ID;
remove those individually through the UI where available. The documented
`tccutil` interface accepts a bundle ID, not an executable path. If the OS refuses
a legacy entry's removal, there is no verified targeted workaround from this
investigation. Do not broaden a failed targeted reset automatically.

For repeatable first-launch testing, a VM restored to a snapshot taken before
the app ran gives a cleaner baseline than repeated resets on a daily-use Mac.
Apple DTS recommends this approach for tangled development consent state:
[helper/TCC discussion](https://developer.apple.com/forums/thread/702907).

## Follow-up scaffolding changes

The research supports persisting the chosen dev signing identity, warning before
an accidental return to ad-hoc signing, offering a Copy Engine App Path action,
correcting the daemon's executable-selection text, explaining row selection
before Remove, and accepting an explicit bundle-scoped PostEvent reset. These
are proposed changes, not implemented by this investigation.

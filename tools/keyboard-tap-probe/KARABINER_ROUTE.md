# Standalone Karabiner key route probe

This probe checks whether Karabiner can suppress the built-in Dictation key
and deliver its press and release to a plain command-line process. The process
does not open an event tap or ask macOS for keyboard access. Karabiner performs
the input capture and calls the process through a private Unix-domain socket.

Build it with:

```sh
./tools/keyboard-tap-probe/build-karabiner-route-probe.sh
```

In one Terminal window, start the receiver:

```sh
./build/keyboard-event-process/SaxonKarabinerRouteProbe serve
```

On this Mac, the rule is enabled in the active Karabiner profile. It matches the
raw `key_code: f5` event confirmed by EventViewer, suppresses it system-wide, and
sends down/up messages to the receiver. Keep the receiver running while using
the key; otherwise the key is still suppressed but no process receives it.
Disable the rule in Karabiner-Elements to restore normal Dictation behavior.
On another profile, import
`build/keyboard-event-process/SaxonKeyboardRouteProbe.json` under **Complex
Modifications**, then enable its rule. Press Control-C to stop the receiver;
SIGTERM also shuts it down promptly and removes its socket.

If the key still opens macOS Dictation, Karabiner did not match the source
event. Check Karabiner-EventViewer's **raw input** view to distinguish the
Dictation consumer key from `F5`; the probe itself requires no TCC permission.

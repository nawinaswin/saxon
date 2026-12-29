"""Local IPC fixture for AppState regressions. No microphone or TCC access."""
import json
import socket
import sys
import time

with open(sys.argv[2]) as source:
    fixtures = [json.loads(line) for line in source]
models = fixtures[1]
models["models"] = models["models"][:1]
granted = False
mode = "clipboard"
bad_status = False
bad_models = False
activity = "ready"
stream_error = ""
warm = False
loaded = True
inactivity_timeout = 300
fail_warm = False
automatic_memory_management = True
fail_memory_management = False
shortcut_event = ""
shortcut_event_ms = 0

with socket.socket(socket.AF_UNIX) as server:
    server.bind(sys.argv[1])
    server.listen()
    while True:
        connection, _ = server.accept()
        with connection:
            request = json.loads(connection.makefile("rb").readline())
            command = request["command"]
            response = {"ok": True}
            if command == "test_grant": granted = True
            elif command == "test_revoke": granted = False
            elif command == "test_bad_status": bad_status = True
            elif command == "test_bad_models": bad_models = True
            elif command == "test_good_models": bad_models = False
            elif command == "test_good_status": bad_status = False
            elif command == "test_recording": activity = "recording"
            elif command == "test_ready": activity = "ready"; stream_error = ""
            elif command == "test_stream_error": stream_error = "Typing permission was revoked"
            elif command == "test_fail_warm": fail_warm = True
            elif command == "test_allow_warm": fail_warm = False
            elif command == "test_fail_memory_management": fail_memory_management = True
            elif command == "test_allow_memory_management": fail_memory_management = False
            elif command in ("test_f5_down", "test_f5_up"):
                shortcut_event = "f5_down" if command == "test_f5_down" else "f5_up"
                shortcut_event_ms = max(time.time_ns() // 1_000_000, shortcut_event_ms + 1)
            elif command == "set_automatic_memory_management":
                if fail_memory_management:
                    response = {"ok": False, "error": "config_write_failed", "message": "Could not save memory management"}
                else:
                    automatic_memory_management = request["params"]["enabled"]
                    response["automatic_memory_management"] = automatic_memory_management
            elif command == "set_warm_mode":
                if fail_warm: response = {"ok": False, "error": "model_load_failed", "message": "Could not load the model"}
                else:
                    warm = request["params"]["enabled"]
                    if warm: loaded = True
                    response["warm"] = warm
            elif command == "eject_model":
                warm = loaded = False
                response.update(warm=False, model_state="unloaded", model="")
            elif command == "set_inactivity_timeout":
                inactivity_timeout = request["params"]["seconds"]
                response["inactivity_timeout_seconds"] = inactivity_timeout
            elif command == "status":
                response = {"ok": True, "state": activity, "recording": activity == "recording",
                            # The cursor overlay distinguishes ordinary recording
                            # from streamed model inference; this fixture models
                            # a recording with the model idle.
                            "model_state": "idle" if loaded else "unloaded",
                            "warm": warm, "inactivity_timeout_seconds": inactivity_timeout,
                            "automatic_memory_management": automatic_memory_management,
                            "stream_error": stream_error, "output_mode": mode,
                            "shortcut_event": shortcut_event, "shortcut_event_ms": shortcut_event_ms,
                            "injection_available": granted}
                if bad_status: response["output_mode"] = 42
            elif command == "list_models":
                response = {"ok": False, "message": "Inventory unavailable"} if bad_models else models
            elif command == "list_audio_devices":
                response.update(audio_devices=[], input_device="")
            elif command == "list_history": response["entries"] = []
            elif command == "transcribe_recording":
                response.update(transcription="The complete Voz transcript.", pending_recording=False)
            elif command == "paste_clipboard": pass
            elif command in ("set_output_mode", "get_output_mode", "request_input_injection"):
                if command == "request_input_injection":
                    raise AssertionError("The app requested permission even though it was granted")
                if command == "set_output_mode":
                    requested = request["params"]["mode"]
                    if requested == "stream" and not granted:
                        response = {"ok": False, "error": "input_injection_unavailable"}
                    else: mode = requested
                if response["ok"]:
                    response.update(output_mode={"mode": mode, "streaming": False},
                                    injection={"available": granted})
            else:
                raise AssertionError(command)
            connection.sendall(json.dumps(response).encode() + b"\n")

"""Local IPC fixture for AppState regressions. No microphone or TCC access."""
import json
import socket
import sys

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
            elif command == "status":
                response = {"ok": True, "state": activity, "recording": activity == "recording",
                            "model_state": "inference" if activity == "recording" else "idle",
                            "stream_error": stream_error, "output_mode": mode,
                            "injection_available": granted}
                if bad_status: response["output_mode"] = 42
            elif command == "list_models":
                response = {"ok": False, "message": "Inventory unavailable"} if bad_models else models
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

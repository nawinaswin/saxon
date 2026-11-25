"""Smoke-test vozd without a microphone, event injection, or model download.

Usage: python3 scripts/tests/test_voz_helper.py 'build/dev/Saxon Dev.app/Contents/Helpers/Saxon Engine.app/Contents/MacOS/vozd' [sample.wav]
The optional sample must be mono 16-bit PCM; only its first eight seconds run.
"""
import json
import os
import select
import subprocess
import sys
import tempfile
import time
import wave

helper = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE)


def receive(request_id):
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        ready, _, _ = select.select([helper.stdout], [], [], max(0, deadline - time.monotonic()))
        assert ready, "Voz helper timed out"
        line = helper.stdout.readline()
        assert line, "Voz helper exited"
        response = json.loads(line)
        if response.get("id") == request_id:
            assert response.get("ok"), response
            return response
    raise AssertionError("Voz helper timed out")


def send(request, pcm=b""):
    helper.stdin.write(json.dumps(request).encode() + b"\n" + pcm)
    helper.stdin.flush()


try:
    send({"id": 1, "op": "ping"})
    receive(1)
    send({"id": 2, "op": "status"})
    status = receive(2)
    # A PCM frame and following header share a buffer. Appending without a
    # live session is a no-op, so this cannot emit text into the active app.
    helper.stdin.write(b'{"id":3,"op":"live_append","bytes":4}\n\0\0\0\0{"id":4,"op":"ping"}\n')
    helper.stdin.flush()
    receive(4)
    if len(sys.argv) > 2:
        assert status["downloaded"], "Download the model explicitly before the speech smoke test"
        with wave.open(sys.argv[2], "rb") as audio:
            assert audio.getnchannels() == 1 and audio.getsampwidth() == 2
            rate = audio.getframerate()
            pcm = audio.readframes(rate * 8)
        send({"id": 5, "op": "transcribe", "sample_rate": rate, "bytes": len(pcm)}, pcm)
        result = receive(5)
        assert result["text"].strip(), "Empty transcript"
        print(f"Voz transcribed {result['duration']:.1f}s of cached sample audio ({len(result['text'].split())} words)")
    print("Voz helper protocol smoke test passed")
finally:
    helper.terminate()
    try:
        helper.wait(timeout=3)
    except subprocess.TimeoutExpired:
        helper.kill()
        helper.wait()

# Preloading must neither download nor run inference when the cache is empty.
with tempfile.TemporaryDirectory(prefix="saxon-voz-load-") as cache:
    result = subprocess.run([sys.argv[1]], input='{"id":10,"op":"load"}\n{"id":11,"op":"status"}\n',
                            text=True, capture_output=True, timeout=15,
                            env=dict(os.environ, SAXON_VOZ_CACHE_ROOT=cache))
    assert result.returncode == 0, result.stderr
    replies = {reply.get("id"): reply for reply in map(json.loads, result.stdout.splitlines())}
    assert replies[10]["ok"] is False and "Download the Voz model" in replies[10]["error"], replies
    assert replies[11]["sample_rate"] == 0 and not replies[11]["downloaded"], replies
    assert not os.listdir(cache), "Preload unexpectedly wrote to the model cache"
    print("Voz preload refuses missing models without downloading or inference")

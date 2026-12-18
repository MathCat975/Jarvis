"""Pretend to be the ESP32: send a WAV file to the Jarvis server over MQTT, print the text.

Useful to test the server without the board. It publishes exactly what
jarvis_node.ino publishes (status, wake, audio chunks, audio/end), waits
for the text on jarvis/<device>/stt, then for the brain's answer (a "say"
command on jarvis/<device>/cmd).

    python tools/fake_esp.py recording.wav            (from src/server, with the venv)
    python tools/fake_esp.py rec.wav --host 192.168.1.20 --device jarvis1 --realtime

The WAV must be 16 kHz, 16-bit, mono (like the ESP32's recordings).
"""

from __future__ import annotations

import argparse
import json
import random
import sys
import threading
import time
import wave

import paho.mqtt.client as mqtt

CHUNK = 1600  # samples per message, as on the ESP32 (100 ms)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("wav")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=1883)
    ap.add_argument("--device", default="fake-esp")
    ap.add_argument("--realtime", action="store_true", help="send at the speed of speech, like the board")
    ap.add_argument("--timeout", type=float, default=120, help="seconds to wait for the text")
    a = ap.parse_args()

    with wave.open(a.wav, "rb") as w:
        if (w.getframerate(), w.getsampwidth(), w.getnchannels()) != (16000, 2, 1):
            print("Need a 16 kHz, 16-bit, mono WAV file.", file=sys.stderr)
            return 2
        pcm = w.readframes(w.getnframes())

    base = f"jarvis/{a.device}/"
    session = random.randint(1, 60000)
    answer: dict = {}
    reply: dict = {}
    got = threading.Event()
    replied = threading.Event()

    def on_message(client, userdata, msg):
        data = json.loads(msg.payload)
        if data.get("session") != session:
            return
        if msg.topic.endswith("/stt"):
            answer.update(data)
            got.set()
        elif data.get("cmd") == "say":        # the brain's answer, as the matrix would show it
            reply.update(data)
            replied.set()

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f"fake-esp-{session}")
    client.will_set(base + "status", '{"online":false}', retain=True)
    client.on_message = on_message
    try:
        client.connect(a.host, a.port, keepalive=30)
    except OSError as exc:
        print(f"Can't reach the broker at {a.host}:{a.port} ({exc}). Is the server running?", file=sys.stderr)
        return 1
    client.subscribe(base + "stt")
    client.subscribe(base + "cmd")
    client.loop_start()
    time.sleep(0.3)

    client.publish(base + "status", json.dumps({"online": True, "state": "idle", "templates": 0}), retain=True)
    client.publish(base + "wake", json.dumps({"session": session, "source": "fake"}))
    chunks = 0
    step = CHUNK * 2
    for off in range(0, len(pcm), step):
        header = session.to_bytes(2, "little") + chunks.to_bytes(2, "little")
        client.publish(base + "audio", header + pcm[off:off + step])
        chunks += 1
        if a.realtime:
            time.sleep(0.1)
    client.publish(base + "audio/end", json.dumps({
        "session": session, "chunks": chunks, "samples": len(pcm) // 2,
        "sample_rate": 16000, "reason": "fake"}))
    t0 = time.time()
    print(f"Sent {len(pcm) / 32000:.1f} s of audio in {chunks} chunks, waiting for the text...")

    ok = got.wait(a.timeout)
    if ok:
        print(f"Text after {time.time() - t0:.1f} s:")
        print(json.dumps(answer, ensure_ascii=False, indent=2))
        if answer.get("answering"):
            print("Waiting for Jarvis's answer...")
            if replied.wait(a.timeout):
                print(f"Jarvis answered after {time.time() - t0:.1f} s: {reply.get('text')}")
            else:
                print("No answer from the brain.", file=sys.stderr)
                ok = False
    client.publish(base + "status", '{"online":false}', retain=True)
    client.loop_stop()
    client.disconnect()
    if not got.is_set():
        print("No text from the server.", file=sys.stderr)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

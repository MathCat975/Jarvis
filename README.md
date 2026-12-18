# Jarvis

A voice assistant built from an ESP32, a KY-038 microphone, a MAX7219 LED
matrix and a speaker. The ESP32 handles the hardware and the wake word; the PC
does the heavy work (speech-to-text with Whisper, then Claude and text-to-speech).
They talk over MQTT, on the same Wi-Fi network.

```
 ESP32 (jarvis_node)                         PC (start.ps1)
 mic -> wake word "Jarvis" ----- MQTT -----> broker -> Whisper
 matrix <- text ------------------------------------- jarvis/<id>/stt
```

## Folders

```
Jarvis/
├── src/
│   ├── esp/                 code that runs on the ESP32 (Arduino sketches)
│   │   ├── jarvis_node/     the assistant: wake word + MQTT audio stream + matrix
│   │   │   ├── wakeword.*   wake word detection (plain C++, also tested on the PC)
│   │   │   ├── test/        PC test bench for wakeword.cpp
│   │   │   └── config.example.h  copy to config.h: Wi-Fi + PC address
│   │   ├── record_to_pc/    records 3 s from the mic and sends it to the PC over USB
│   │   └── mic_diag/        prints the mic's real voltage (troubleshooting)
│   ├── server/              Python web server that runs on the PC
│   │   ├── requirements.txt
│   │   ├── requirements-gpu.txt  CUDA libraries (installed only with an NVIDIA GPU)
│   │   ├── jarvis/
│   │   │   ├── __main__.py  entry point (python -m jarvis)
│   │   │   ├── config/      settings schema + saving to data/
│   │   │   ├── services/    Claude connection test, serial port list
│   │   │   ├── voice/       MQTT broker + link with the ESP32 + Whisper
│   │   │   └── web/         JSON API, serves src/front
│   │   └── tools/
│   │       ├── listen.ps1   receives recordings from the ESP32 and plays them on the PC
│   │       └── fake_esp.py  sends a WAV over MQTT like the ESP32 (test without the board)
│   └── front/               the settings page (HTML / CSS / JS, no build step)
├── data/                    settings.json, secrets.json, recordings/ (git-ignored)
└── start.ps1                starts everything (settings page, MQTT, Whisper)
```

## Hardware

| Part | ESP32 pin |
|---|---|
| KY-038 AO | GPIO34 (3.3 V on +, GND on G) |
| MAX7219 DIN / CS / CLK | GPIO23 / GPIO19 / GPIO18 (5 V, GND) |
| Speaker | GPIO25 (DAC) and GND, no amplifier for now (not used yet) |

## Starting the server (PC)

Needs Python 3.10+. From the Jarvis folder:

```powershell
.\start.ps1
```

The first run creates `src\server\.venv` and installs the packages (Whisper
included, plus the CUDA libraries if the PC has an NVIDIA card: a few hundred
MB to a few GB). The first start also downloads the Whisper model. It then
opens the settings page, http://127.0.0.1:8765/, and starts the MQTT broker on
port 1883 for the ESP32.

Windows asks once whether Python may use the network: allow it on **private
networks**, otherwise the ESP32 can't reach the broker.

Use that address. Opening `src/front/index.html` directly or with VS Code's
Live Preview shows the page, but its settings and dropdowns can't load without
the server.

On the page you can:

- save your **Anthropic API key** (create one at platform.claude.com) and test it;
- pick the Claude model and effort, Jarvis's name, language and personality;
- pick the Whisper model and the Piper voice;
- pick the ESP32's USB port and the matrix brightness;
- card **05 Voice (MQTT)**: the address to put in the ESP32's `config.h`, the
  board's state, record the wake word, set its sensitivity, and the last
  commands Whisper heard.

Everything is saved in `data/`, which is git-ignored. The API key is only
stored there and is never sent back to the page. The page only listens on
127.0.0.1, so other devices on your network can't reach it.

If no key is saved, the Anthropic SDK falls back to the `ANTHROPIC_API_KEY`
environment variable or an `ant auth login` sign-in.

## Listening to the mic on the PC

1. Upload `src/esp/record_to_pc` (board "ESP32 Dev Module").
2. Close the Arduino IDE (only one program can use the COM port).
3. From `src/server/tools`: `powershell -ExecutionPolicy Bypass -File .\listen.ps1`
4. Press BOOT on the ESP32 (or Enter in the terminal), talk for 3 s, and the
   recording plays on the PC. Files are saved in `src/server/tools/recordings/`.

## The assistant on the ESP32 (`jarvis_node`)

1. In the Arduino IDE, install the libraries **MD_Parola**, **MD_MAX72XX**,
   **PubSubClient** and **ArduinoJson** (Library Manager). Board: "ESP32 Dev
   Module" (Arduino-ESP32 core 3.x or 4.x; tested to compile with 3.3.13 and 4.0.0).
2. Copy `src/esp/jarvis_node/config.example.h` to `config.h` and fill in the
   Wi-Fi name and password, and `MQTT_HOST` = the address shown on the
   settings page (card 05). The ESP32 and the PC must be on the same network:
   a phone hotspot works; school Wi-Fi often blocks devices from talking to
   each other.
3. Start the server on the PC (`.\start.ps1`), then upload `jarvis_node`.
   The Serial Monitor (115200) should say `[MIC] ~16000 samples/s` and
   `[MQTT] connected`, and the board appears online on the settings page.

**Teach it the wake word** (once, stored in the ESP32's flash): hold BOOT for
1.5 s, or click "Record wake word" on the settings page. The matrix shows
`SAY 1/3`: say "Jarvis", wait for `SAY 2/3`, and so on. Speak like you will
later, at the same distance from the mic. Each person who will use it clicks
"Add a voice" and records their own 3 takes (up to 6 takes in total).

**Use it**: say "Jarvis", **wait for the listening animation**, then say the
command. It stops after 0.8 s of silence (or 10 s max). The matrix shows the
"thinking" frame, then scrolls the text Whisper heard. A short press on BOOT
also starts listening (no wake word), or stops it.

### How the wake word works

It's template matching, not a neural network: no dataset to collect, and it
fits in a plain ESP32 without PSRAM. Every 20 ms the sound becomes 12 numbers
(MFCC: the shape of the spectrum, loudness left out); each recorded take is a
sequence of those. The last ~1.5 s of sound is compared with each take using
DTW (dynamic time warping), which lines up two sequences even if one is said
faster. The threshold comes from how close your own takes are to each other,
times the sensitivity (1.15 by default). Since the takes are recorded through
the same KY-038, its poor sound is the same at enrollment and in use.

Limits, measured with the PC test bench on synthetic voices passed through a
KY-038-like filter with the real mic's noise (15 dB signal to noise, close to
the real mic's ~13 dB): 7/7 "Jarvis" said alone detected (5 speeds, question
and exclamation), plus "Jarvis... what time is it?" with a pause; 0 false
wake-ups on 32 other words and sentences, including close ones ("Harvest",
"Travis", "Jars", "Garbage", "Java"). But:

- it only recognises the voices that recorded takes ("Add a voice" for each person);
- "Jarvis, what time is it" said **in one breath** is not detected, nor
  "Hey Jarvis": say "Jarvis" alone, then pause;
- in a noisier room (8 dB) one close word ("Harvest") woke it up. If it wakes
  up by itself, lower the sensitivity; if it misses you, raise it. The
  settings page shows the "closest sound" score to help.

Test bench (needs g++; the WAVs must be 16 kHz 16-bit mono):

```powershell
cd src\esp\jarvis_node
g++ -O2 -std=c++17 -I. test\ww_test.cpp wakeword.cpp -o test\ww_test.exe
test\ww_test.exe take1.wav take2.wav take3.wav -- test1.wav test2.wav
```

## MQTT topics

Everything is under `jarvis/<DEVICE_ID>/` (`jarvis1` by default).

| Topic | From | Content |
|---|---|---|
| `status` | ESP32 | retained JSON: `online`, `state`, `templates`, `threshold`, `sensitivity`, `closest`, `rssi`... (`{"online":false}` when it drops) |
| `wake` | ESP32 | JSON `{"session", "source": "voice"/"button", "score", "threshold"}` |
| `audio` | ESP32 | binary: session (u16 little-endian), chunk number (u16), then 16-bit PCM, 16 kHz mono (100 ms per message) |
| `audio/end` | ESP32 | JSON `{"session", "chunks", "samples", "reason": "silence"/"no_speech"/"max_length"/"button"...}` |
| `event` | ESP32 | JSON `{"event": "enroll_take"/"enroll_done"..., "detail"}` |
| `stt` | server | JSON `{"session", "ok", "text", "command" (text without "Jarvis"), "reason", "audio_seconds", "stt_seconds"}` |
| `cmd` | server | JSON `{"cmd": "listen"/"stop"/"enroll"/"forget"/"sensitivity"/"brightness"/"say", "value", "append", "text"}` |

You can watch it all with MQTTX: connect to the PC's address, port 1883, and
subscribe to `jarvis/#`. Every command's audio is also saved in
`data/recordings/<device>/` (WAV), handy to check what the mic really heard.

Test the server without the board (from `src\server`, with the server running):

```powershell
.\.venv\Scripts\python tools\fake_esp.py some_recording.wav
```

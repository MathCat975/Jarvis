# Jarvis

A voice assistant built from an ESP32, a KY-038 microphone, a MAX7219 LED
matrix and a speaker. The ESP32 handles the hardware and wakes up on a double clap; the PC
does the heavy work (speech-to-text with Whisper, then Claude and text-to-speech).
They talk over MQTT, on the same Wi-Fi network.

```
 ESP32 (jarvis_node)                         PC (start.ps1)
 mic -> 2 claps -> your voice -- MQTT ---> broker -> Whisper -> brain
 matrix <- answer ----------------------------------- (Claude or DeepSeek...)
```

## Folders

```
Jarvis/
├── src/
│   ├── esp/                 code that runs on the ESP32 (Arduino sketches)
│   │   ├── jarvis_node/     the assistant: double clap + MQTT audio stream + matrix
│   │   │   ├── clap.*       double-clap detection (plain C++, also tested on the PC)
│   │   │   ├── test/        PC test bench for clap.cpp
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

- save and test your **API keys**: Anthropic (Claude, needed), and optionally OpenAI, Google Gemini,
  Groq, ElevenLabs and OpenWeather (stored in `data/secrets.json` only);
- pick the **brain**: Claude (model and effort), or any OpenAI-compatible site
  (API address + model, e.g. `https://codeify.cc/v1` and `deepseek-v4.1-flash-1214`,
  with its key saved as "OpenAI-compatible site");
- pick Jarvis's name, language and personality;
- pick the Whisper model and the Piper voice;
- pick the ESP32's USB port and the matrix brightness;
- card **06 Voice (MQTT)**: the address to put in the ESP32's `config.h`, the
  board's state, how loud a clap must be, and the last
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
   settings page (card 06). The ESP32 and the PC must be on the same network:
   a phone hotspot works; school Wi-Fi often blocks devices from talking to
   each other.
3. Start the server on the PC (`.\start.ps1`), then upload `jarvis_node`.
   The Serial Monitor (115200) should say `[MIC] ~16000 samples/s` and
   `[MQTT] connected`, and the board appears online on the settings page.

**Use it**: clap twice quickly (0.1 to 0.6 s apart), **wait for the
listening animation**, then say the command. It stops after 0.8 s of silence
(or 10 s max). The matrix shows the "thinking" frame while Whisper and the
brain (card 02) work, then scrolls Jarvis's answer. Jarvis remembers the last
few questions for 5 minutes, so follow-ups like "and tomorrow?" work.
Pressing BOOT also starts listening (no claps needed), or stops it.

Without the board, type a question in card 02's **Try it** box, or send a
recording as if the ESP32 had heard it (`tools\fake_esp.py`, below).

### How the double clap is detected

On the ESP32, every 4 ms of sound is compared with the room's noise level
(tracked all the time). A clap is a sound that:

- jumps by 10 dB or more within ~4 ms, to at least **+20 dB** above the room;
- comes out of silence (the 16 ms before it are calm);
- is over in under 80 ms (its echo in the room included).

Two claps 0.12 to 0.6 s apart, with nobody talking between them and 100 ms
of calm after the second, wake it up. Speech doesn't pass: on the KY-038 it
peaks at about +19 dB, its syllables build up instead of jumping, and they
come in a row.

Tested with the PC test bench on the real KY-038 recordings: 3/3 double claps
found in `audio/raw/clap.wav`, nothing in the speech and room-noise takes, and
0 false wake-ups on 118 other spoken sentences and words (synthetic voices
passed through a KY-038-like filter with the mic's real noise). Single claps
and claps 1 s apart are ignored; a double clap made over someone talking is
still detected.

Limits: claps 6 dB quieter than in `clap.wav` (from further away) are missed
at +20 dB. The settings page shows "loudest clap in the last 10 s": if your
claps don't reach the threshold, lower "Clap loudness needed" (at +18,
the real speech takes still gave nothing, but one long synthetic sentence woke it up). A third
clap right after still wakes it up, and two other short sharp noises in a row
(two knocks on a table, a door banging twice) probably will too: not tested yet.

Test bench (needs g++; WAVs in 16 kHz 16-bit mono):

```powershell
cd src\esp\jarvis_node
g++ -O2 -std=c++17 -I. test\clap_test.cpp clap.cpp -o test\clap_test.exe
test\clap_test.exe --db 20 recording1.wav recording2.wav
```

## MQTT topics

Everything is under `jarvis/<DEVICE_ID>/` (`jarvis1` by default).

| Topic | From | Content |
|---|---|---|
| `status` | ESP32 | retained JSON: `online`, `state`, `clap_db`, `loudest_clap`, `noise_db`, `rssi`... (`{"online":false}` when it drops) |
| `wake` | ESP32 | JSON `{"session", "source": "claps"/"button"/"server"}` |
| `audio` | ESP32 | binary: session (u16 little-endian), chunk number (u16), then 16-bit PCM, 16 kHz mono (100 ms per message) |
| `audio/end` | ESP32 | JSON `{"session", "chunks", "samples", "reason": "silence"/"no_speech"/"max_length"/"button"...}` |
| `stt` | server | JSON `{"session", "ok", "text", "command" (text without "Jarvis"), "reason", "audio_seconds", "stt_seconds"}` |
| `cmd` | server | JSON `{"cmd": "listen"/"stop"/"clap_db"/"brightness"/"say", "value", "text"}` |

You can watch it all with MQTTX: connect to the PC's address, port 1883, and
subscribe to `jarvis/#`. Every command's audio is also saved in
`data/recordings/<device>/` (WAV), handy to check what the mic really heard.

Test the server without the board (from `src\server`, with the server running):

```powershell
.\.venv\Scripts\python tools\fake_esp.py some_recording.wav
```

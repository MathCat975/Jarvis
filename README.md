# Jarvis

A voice assistant built from an ESP32, a KY-038 microphone, a MAX7219 LED
matrix and a speaker. The ESP32 handles the hardware; the PC does the thinking
(speech-to-text, Claude, text-to-speech).

## Folders

```
Jarvis/
├── src/
│   ├── esp/                 code that runs on the ESP32 (Arduino sketches)
│   │   ├── record_to_pc/    records 3 s from the mic and sends it to the PC over USB
│   │   └── mic_diag/        prints the mic's real voltage (troubleshooting)
│   ├── server/              Python web server that runs on the PC
│   │   ├── requirements.txt
│   │   ├── jarvis/
│   │   │   ├── __main__.py  entry point (python -m jarvis)
│   │   │   ├── config/      settings schema + saving to data/
│   │   │   ├── services/    Claude connection test, serial port list
│   │   │   └── web/         JSON API, serves src/front
│   │   └── tools/
│   │       └── listen.ps1   receives recordings from the ESP32 and plays them on the PC
│   └── front/               the settings page (HTML / CSS / JS, no build step)
├── data/                    created on first save: settings.json, secrets.json (git-ignored)
└── start.ps1                starts the settings page
```

## Hardware

| Part | ESP32 pin |
|---|---|
| KY-038 AO | GPIO34 (3.3 V on +, GND on G) |
| MAX7219 DIN / CS / CLK | GPIO23 / GPIO19 / GPIO18 (5 V, GND) |
| Speaker | GPIO25 (DAC) and GND, no amplifier for now |

## Settings page

Needs Python 3.10+. From the Jarvis folder:

```powershell
.\start.ps1
```

The first run creates `src\server\.venv` and installs the packages. It then
opens http://127.0.0.1:8765/ in your browser.

Use that address. Opening `src/front/index.html` directly or with VS Code's
Live Preview shows the page, but its settings and dropdowns can't load without
the server.

On the page you can:

- save your **Anthropic API key** (create one at platform.claude.com) and test it;
- pick the Claude model and effort, Jarvis's name, language and personality;
- set the wake word, Whisper model and Piper voice;
- pick the ESP32's USB port and the matrix brightness.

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

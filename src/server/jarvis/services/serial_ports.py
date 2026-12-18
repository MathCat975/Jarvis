"""List the PC's serial (COM) ports so the page can offer them in a dropdown."""

from __future__ import annotations

from serial.tools import list_ports

# USB-to-serial chips found on ESP32 boards: Silicon Labs CP210x, WCH CH340, Espressif native USB
_ESP32_USB_VIDS = {0x10C4, 0x1A86, 0x303A}


def list_serial_ports() -> list[dict]:
    ports = []
    for p in sorted(list_ports.comports(), key=lambda p: p.device):
        ports.append(
            {
                "device": p.device,
                "description": p.description,
                "likely_esp32": p.vid in _ESP32_USB_VIDS,
            }
        )
    return ports

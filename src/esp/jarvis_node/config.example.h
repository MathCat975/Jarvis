// Copy this file to config.h (same folder) and fill it in.
// config.h is git-ignored: your Wi-Fi password stays on your PC.
#pragma once

#define WIFI_SSID "your-wifi"
#define WIFI_PASS "your-password"

// The PC running the Jarvis server (.\start.ps1). Its address is shown on the
// settings page, card "Voice (MQTT)". The ESP32 and the PC must be on the same
// network (a phone hotspot works; school Wi-Fi often blocks devices from each other).
#define MQTT_HOST "192.168.1.20"
#define MQTT_PORT 1883

// Topics are jarvis/<DEVICE_ID>/... ; change it if several boards share a broker.
#define DEVICE_ID "jarvis1"

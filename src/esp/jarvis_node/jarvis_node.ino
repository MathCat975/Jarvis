/*
  Jarvis node: wakes up on a double clap (on the ESP32), speech-to-text on
  the server, over MQTT.

  1. The KY-038 is sampled all the time (ADC in DMA mode, 16 kHz).
  2. Two quick claps are detected here, on the ESP32 (clap.cpp).
  3. The matrix then shows it is listening and the audio is streamed to the
     server over MQTT until you stop talking.
  4. The server runs Whisper, then the brain (Claude or another model) answers;
     the matrix shows the "thinking" frame, then scrolls the answer.

  Clap twice, wait for the listening animation, then say the command.

  BOOT button: press = listen now (no claps needed), or stop listening.

  Libraries: MD_Parola, MD_MAX72XX, PubSubClient, ArduinoJson (v7).
  Board: "ESP32 Dev Module", Arduino-ESP32 core 3.x.
  Copy config.example.h to config.h first.

  MQTT topics (all under jarvis/<DEVICE_ID>/):
    status     ESP -> retained JSON: online, state, clap_db, loudest_clap...
    wake       ESP -> JSON when a double clap (or the button) starts a session
    audio      ESP -> binary: session (u16 LE), seq (u16 LE), then 16-bit PCM 16 kHz mono
    audio/end  ESP -> JSON: session, chunks, samples, reason
    stt        server -> JSON: session, text, ok, answering (true: an answer follows as "say")
    cmd        server -> JSON: {"cmd": "listen"|"stop"|"clap_db"|"brightness"|"say", ...}
                              "say" may carry "session": the command it answers
*/

#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <MD_Parola.h>
#include <MD_MAX72xx.h>
#include <SPI.h>
#include "esp_adc/adc_continuous.h"

#if __has_include("config.h")
#include "config.h"
#else
#error "Copy config.example.h to config.h and put your Wi-Fi and the PC's address in it."
#endif

#include "clap.h"
#include "jarvis_anim.h"

// ------------------------------------------------------------------ pins
#define HARDWARE_TYPE MD_MAX72XX::FC16_HW
#define MAX_DEVICES   4
#define CS_PIN        19            // DIN 23, CLK 18 (hardware SPI)
#define MIC_CHANNEL   ADC_CHANNEL_6 // GPIO34 = ADC1 channel 6
#define SPEAKER_PIN   25
#define BOOT_BUTTON   0

// Matrix orientation, same switches as the animation editor's test sketch
const bool FLIP_X = false;
const bool FLIP_Y = false;

// ------------------------------------------------------------------ audio
const uint32_t ADC_RATE = 32000;    // ESP32 can't go under 20 kHz: 2 samples are averaged -> 16 kHz
const uint32_t RING = 16384;        // ~1 s of 16 kHz audio (power of 2)
const int CHUNK = 1600;             // 100 ms per MQTT message (3.2 KB)
const int PREROLL = 0;              // start right after the claps (no need to send them)

const int END_SILENCE_FRAMES = 40;  // 800 ms of quiet ends the command
const int NO_SPEECH_FRAMES = 200;   // nothing said within 4 s: give up
const int MAX_FRAMES = 500;         // 10 s max

MD_Parola matrix(HARDWARE_TYPE, CS_PIN, MAX_DEVICES);
WiFiClient net;
PubSubClient mqtt(net);
Preferences prefs;

clap::Detector claps;

adc_continuous_handle_t adc = nullptr;
int16_t *ring = nullptr;            // allocated in setup (static RAM is small)
volatile uint32_t ringWrite = 0;    // samples written so far (wraps, used modulo RING)
volatile uint32_t adcSamples = 0;
uint32_t readPos = 0;               // next sample for the clap detector
uint32_t overruns = 0;
float measuredRate = 0;

String topicBase, tStatus, tWake, tAudio, tAudioEnd, tStt, tCmd;

enum State { IDLE, LISTENING, WAITING, SHOWING };
State state = IDLE;
const char *STATE_NAMES[] = {"idle", "listening", "waiting", "showing"};

// session (one command)
uint16_t session = 0;
uint32_t streamPos = 0;
uint16_t chunkSeq = 0;
uint32_t streamSamples = 0;
int frames = 0, voiced = 0, quiet = 0;
uint32_t waitUntil = 0;

// ------------------------------------------------------------------ display
const JarvisAnim *anim = nullptr;
uint8_t animFrame = 0;
uint32_t animNext = 0;
bool textMode = false;
bool textScrolls = false;
char textBuf[420];                  // answers are cut to 400 characters by the server

void drawFrame(const uint8_t *frame) {
  MD_MAX72XX *mx = matrix.getGraphicObject();
  mx->control(MD_MAX72XX::UPDATE, MD_MAX72XX::OFF);
  mx->clear();
  for (uint8_t x = 0; x < 32; x++) {
    const uint8_t col = pgm_read_byte(frame + x);
    for (uint8_t y = 0; y < 8; y++) {
      const uint8_t row = FLIP_Y ? 7 - y : y;
      const uint8_t c = FLIP_X ? x : 31 - x;   // MD_MAX72XX counts columns right to left
      mx->setPoint(row, c, col & (1 << y));
    }
  }
  mx->control(MD_MAX72XX::UPDATE, MD_MAX72XX::ON);
}

void playAnim(const JarvisAnim &a) {
  textMode = false;
  anim = &a;
  animFrame = 0;
  animNext = 0;
}

// The matrix font has no accents: "é" -> "e", etc.
void foldAscii(const char *in, char *out, size_t size) {
  size_t o = 0;
  for (const uint8_t *p = (const uint8_t *)in; *p && o + 1 < size; p++) {
    if (*p < 0x80) { out[o++] = *p; continue; }
    if (*p == 0xC3 && p[1]) {
      const uint8_t c = *++p;
      const char *map = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
      out[o++] = (c >= 0x80 && c <= 0xBF) ? map[c - 0x80] : '?';
    } else if (*p == 0xC5 && (p[1] == 0x93 || p[1] == 0x92)) {      // œ Œ
      p++;
      if (o + 2 < size) { out[o++] = 'o'; out[o++] = 'e'; }
    } else if (*p == 0xE2 && p[1] == 0x80 && p[2]) {                // ’ “ ” …
      p += 2;
      out[o++] = (*p == 0x99 || *p == 0x98) ? '\'' : (*p == 0xA6 ? '.' : '"');
    } else {
      while ((p[1] & 0xC0) == 0x80) p++;                            // skip other characters
    }
  }
  out[o] = 0;
}

void showText(const char *utf8, bool scroll) {
  foldAscii(utf8, textBuf, sizeof textBuf);
  anim = nullptr;
  textMode = true;
  textScrolls = scroll;
  matrix.displayClear();
  if (scroll) matrix.displayText(textBuf, PA_LEFT, 35, 0, PA_SCROLL_LEFT, PA_SCROLL_LEFT);
  else matrix.displayText(textBuf, PA_CENTER, 0, 0, PA_PRINT, PA_NO_EFFECT);
}

// Returns true when a scrolling text has finished.
bool displayTick() {
  if (textMode) return matrix.displayAnimate();
  if (anim && millis() >= animNext) {
    drawFrame(anim->frames[animFrame]);
    animNext = millis() + anim->durations[animFrame];
    animFrame = (animFrame + 1) % anim->count;
  }
  return false;
}

// ------------------------------------------------------------------ audio capture
void audioTask(void *) {
  static uint8_t buf[1024];
  uint32_t got = 0;
  int acc = 0, accN = 0;
  float dc = -1;
  for (;;) {
    if (adc_continuous_read(adc, buf, sizeof buf, &got, 1000) != ESP_OK) continue;
    for (uint32_t i = 0; i + SOC_ADC_DIGI_RESULT_BYTES <= got; i += SOC_ADC_DIGI_RESULT_BYTES) {
      const adc_digi_output_data_t *p = (const adc_digi_output_data_t *)&buf[i];
      if (p->type1.channel != MIC_CHANNEL) continue;
      adcSamples = adcSamples + 1;
      acc += p->type1.data;
      if (++accN < 2) continue;
      const float s = acc * 0.5f;
      acc = accN = 0;
      if (dc < 0) dc = s;
      dc += (s - dc) * (1.0f / 2048);                  // remove the mic's resting level
      const float v = (s - dc) * 16.0f;                // 12-bit -> 16-bit
      ring[ringWrite % RING] = (int16_t)(v > 32767 ? 32767 : (v < -32767 ? -32767 : v));
      ringWrite = ringWrite + 1;
    }
  }
}

void startAdc() {
  adc_continuous_handle_cfg_t hcfg = {};
  hcfg.max_store_buf_size = 4096;
  hcfg.conv_frame_size = 1024;
  ESP_ERROR_CHECK(adc_continuous_new_handle(&hcfg, &adc));

  adc_digi_pattern_config_t pattern = {};
  pattern.atten = ADC_ATTEN_DB_12;                     // 0 - 3.3 V
  pattern.channel = MIC_CHANNEL;
  pattern.unit = ADC_UNIT_1;
  pattern.bit_width = SOC_ADC_DIGI_MAX_BITWIDTH;

  adc_continuous_config_t cfg = {};
  cfg.pattern_num = 1;
  cfg.adc_pattern = &pattern;
  cfg.sample_freq_hz = ADC_RATE;
  cfg.conv_mode = ADC_CONV_SINGLE_UNIT_1;
  // cfg.format stays 0 = TYPE1 (the only format of the original ESP32; deprecated field in core 4)
  ESP_ERROR_CHECK(adc_continuous_config(adc, &cfg));
  ESP_ERROR_CHECK(adc_continuous_start(adc));
  xTaskCreatePinnedToCore(audioTask, "audio", 4096, nullptr, 10, nullptr, 1);
}

// ------------------------------------------------------------------ MQTT
void publishJson(const String &topic, JsonDocument &doc, bool retained = false) {
  char out[512];
  const size_t n = serializeJson(doc, out, sizeof out);
  mqtt.publish(topic.c_str(), (const uint8_t *)out, n, retained);
}

void publishStatus() {
  if (!mqtt.connected()) return;
  JsonDocument doc;
  doc["online"] = true;
  doc["state"] = STATE_NAMES[state];
  doc["ip"] = WiFi.localIP().toString();
  doc["rssi"] = WiFi.RSSI();
  doc["clap_db"] = claps.loudness();                    // how loud a clap must be (dB over the room)
  const float loudest = claps.loudestClap();
  if (loudest >= 0) doc["loudest_clap"] = loudest;      // loudest clap heard since the last status
  doc["claps"] = claps.claps();
  doc["noise_db"] = claps.floorDb();
  doc["sample_rate"] = (int)measuredRate;
  doc["overruns"] = overruns;
  doc["uptime"] = millis() / 1000;
  publishJson(tStatus, doc, true);
}

void setState(State s) {
  state = s;
  switch (s) {
    case IDLE:      playAnim(ANIM_VEILLE); break;
    case LISTENING: playAnim(ANIM_ECOUTE); break;
    case WAITING:   playAnim(ANIM_REFLECHIT); break;
    default: break;
  }
  publishStatus();
}

bool sendChunk(int n) {
  static int16_t pcm[CHUNK];
  for (int i = 0; i < n; i++) pcm[i] = ring[(streamPos + i) % RING];
  const uint8_t header[4] = {(uint8_t)session, (uint8_t)(session >> 8), (uint8_t)chunkSeq, (uint8_t)(chunkSeq >> 8)};
  if (!mqtt.beginPublish(tAudio.c_str(), 4 + n * 2, false)) return false;
  mqtt.write(header, 4);
  mqtt.write((const uint8_t *)pcm, n * 2);
  if (!mqtt.endPublish()) return false;
  streamPos += n;
  streamSamples += n;
  chunkSeq++;
  return true;
}

void startListening(const char *source) {
  if (!mqtt.connected()) {
    showText("OFFLINE", false);
    state = SHOWING;
    waitUntil = millis() + 1500;
    return;
  }
  session++;
  chunkSeq = 0;
  streamSamples = 0;
  frames = voiced = quiet = 0;
  streamPos = ringWrite - PREROLL;
  JsonDocument doc;
  doc["session"] = session;
  doc["source"] = source;
  publishJson(tWake, doc);
  Serial.printf("[WAKE] %s, session %u\n", source, session);
  setState(LISTENING);
}

void stopListening(const char *reason) {
  if (state != LISTENING) return;
  while (ringWrite - streamPos >= (uint32_t)CHUNK) if (!sendChunk(CHUNK)) break;
  const int rest = ringWrite - streamPos;
  if (rest > 0) sendChunk(rest);
  JsonDocument doc;
  doc["session"] = session;
  doc["chunks"] = chunkSeq;
  doc["samples"] = streamSamples;
  doc["sample_rate"] = clap::SAMPLE_RATE;
  doc["reason"] = reason;
  publishJson(tAudioEnd, doc);
  Serial.printf("[END] %s, %u samples (%.1f s)\n", reason, streamSamples, streamSamples / 16000.0f);
  waitUntil = millis() + 20000;                         // give up on the server after 20 s
  setState(WAITING);
}

void streamAudio() {
  if (state != LISTENING) return;
  if (ringWrite - streamPos > RING - CHUNK) {           // network too slow: audio lost
    overruns++;
    stopListening("overflow");
    return;
  }
  while (ringWrite - streamPos >= (uint32_t)CHUNK) {
    if (!sendChunk(CHUNK)) { stopListening("network"); return; }
  }
}

void onFrame(bool fired, bool speech, bool still) {
  switch (state) {
    case IDLE:
    case SHOWING:
      if (fired) startListening("claps");
      break;
    case LISTENING:
      frames++;
      if (speech) voiced++;
      quiet = still ? 0 : quiet + 1;
      if (voiced >= 5 && quiet >= END_SILENCE_FRAMES) stopListening("silence");
      else if (voiced < 5 && frames >= NO_SPEECH_FRAMES) stopListening("no_speech");
      else if (frames >= MAX_FRAMES) stopListening("max_length");
      break;
    default:
      break;
  }
}

void processAudio() {
  int16_t hop[clap::HOP];
  while (ringWrite - readPos >= (uint32_t)clap::HOP) {
    if (ringWrite - readPos > RING - 2 * clap::HOP) {   // fell behind: skip ahead
      readPos = ringWrite - clap::HOP;
      overruns++;
    }
    for (int i = 0; i < clap::HOP; i++) hop[i] = ring[(readPos + i) % RING];
    readPos += clap::HOP;
    const bool fired = claps.push(hop);
    onFrame(fired, claps.isSpeech(), claps.stillSpeech());
    streamAudio();                                      // keep the stream flowing between frames
  }
}

void onMessage(char *topic, byte *payload, unsigned int len) {
  JsonDocument doc;
  if (deserializeJson(doc, payload, len)) return;
  const String t(topic);
  if (t == tStt) {
    if (doc["session"] != session) return;
    const char *text = doc["text"] | "";
    const bool ok = doc["ok"] | false;
    Serial.printf("[STT] %s\n", ok ? text : "(not understood)");
    if (ok && (doc["answering"] | false)) {
      // The brain's answer follows as a "say" command: keep thinking until then.
      state = WAITING;
      waitUntil = millis() + 60000;
      playAnim(ANIM_REFLECHIT);
      publishStatus();
      return;
    }
    showText(ok && *text ? text : "?", ok && *text);
    state = SHOWING;
    waitUntil = millis() + (ok && *text ? 30000 : 1500);  // scrolling ends it earlier
    publishStatus();
    return;
  }
  if (t != tCmd) return;
  const String cmd = doc["cmd"] | "";
  if (cmd == "listen" && (state == IDLE || state == SHOWING)) startListening("server");
  else if (cmd == "stop") stopListening("server");
  else if (cmd == "clap_db") {
    claps.setLoudness(doc["value"] | 20.0f);
    prefs.begin("jarvis", false);
    prefs.putFloat("clap_db", claps.loudness());
    prefs.end();
    publishStatus();
  } else if (cmd == "brightness") {
    matrix.setIntensity(constrain((int)(doc["value"] | 2), 0, 15));
  } else if (cmd == "say") {
    // An answer for an older command (the user started a new one since): ignore it.
    if (doc["session"].is<int>() && doc["session"] != session) return;
    Serial.printf("[SAY] %s\n", (const char *)(doc["text"] | ""));
    showText(doc["text"] | "", true);
    state = SHOWING;
    waitUntil = millis() + 30000;
  }
}

void keepConnected() {
  static uint32_t lastTry = 0;
  if (WiFi.status() != WL_CONNECTED || mqtt.connected()) return;
  if (millis() - lastTry < 3000) return;
  lastTry = millis();
  String id = "jarvis-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  Serial.printf("[MQTT] connecting to %s:%d...\n", MQTT_HOST, MQTT_PORT);
  if (mqtt.connect(id.c_str(), nullptr, nullptr, tStatus.c_str(), 0, true, "{\"online\":false}")) {
    mqtt.subscribe(tCmd.c_str());
    mqtt.subscribe(tStt.c_str());
    Serial.println("[MQTT] connected");
    publishStatus();
  } else {
    Serial.printf("[MQTT] failed (state %d). Is the server running, and is MQTT_HOST its address?\n", mqtt.state());
  }
}

void handleButton() {
  static uint32_t downAt = 0;
  const bool down = digitalRead(BOOT_BUTTON) == LOW;
  if (down && !downAt) downAt = millis();
  if (!down && downAt) {
    const uint32_t held = millis() - downAt;
    downAt = 0;
    if (held < 30) return;                              // contact bounce
    if (state == LISTENING) stopListening("button");
    else if (state == IDLE || state == SHOWING) startListening("button");
  }
}

void setup() {
  pinMode(SPEAKER_PIN, OUTPUT);                         // keep the speaker quiet
  digitalWrite(SPEAKER_PIN, LOW);
  pinMode(BOOT_BUTTON, INPUT_PULLUP);
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== Jarvis node ===");

  matrix.begin();
  matrix.setIntensity(2);
  showText("HELLO", false);
  matrix.displayAnimate();

  topicBase = String("jarvis/") + DEVICE_ID + "/";
  tStatus = topicBase + "status";
  tWake = topicBase + "wake";
  tAudio = topicBase + "audio";
  tAudioEnd = topicBase + "audio/end";
  tStt = topicBase + "stt";
  tCmd = topicBase + "cmd";

  ring = (int16_t *)calloc(RING, sizeof(int16_t));
  if (!ring) {
    showText("NO MEM", false);
    matrix.displayAnimate();
    Serial.println("[ERR] not enough memory");
    while (true) delay(1000);
  }

  prefs.begin("jarvis", true);
  claps.setLoudness(prefs.getFloat("clap_db", 20.0f));
  prefs.end();
  Serial.printf("[CLAPS] wake up on 2 claps louder than +%.0f dB over the room\n", claps.loudness());

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);                                 // lower latency for the audio stream
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(onMessage);
  mqtt.setBufferSize(1024);                             // incoming texts; audio bypasses this buffer
  mqtt.setKeepAlive(15);

  startAdc();
  delay(1000);
  measuredRate = ringWrite;                             // samples in the first second
  Serial.printf("[MIC] %.0f samples/s (should be ~16000), ADC %u/s\n", measuredRate, adcSamples);
  readPos = ringWrite;

  setState(IDLE);
}

void loop() {
  keepConnected();
  mqtt.loop();
  handleButton();
  processAudio();
  streamAudio();

  const bool textDone = displayTick();
  if (state == SHOWING && ((textDone && textScrolls) || millis() > waitUntil)) setState(IDLE);
  if (state == WAITING && millis() > waitUntil) {
    showText("NO SERVER", false);
    state = SHOWING;
    waitUntil = millis() + 1500;
  }

  static uint32_t lastStatus = 0;
  if (millis() - lastStatus > 10000) { lastStatus = millis(); publishStatus(); }
}

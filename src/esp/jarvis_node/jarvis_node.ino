/*
  Jarvis node: wake word on the ESP32, speech-to-text on the server, over MQTT.

  1. The KY-038 is sampled all the time (ADC in DMA mode, 16 kHz).
  2. The wake word ("Jarvis") is detected here, on the ESP32 (wakeword.cpp).
  3. After the wake word, the matrix shows it is listening and the audio is
     streamed to the server over MQTT until you stop talking.
  4. The server runs Whisper and sends the text back; the matrix scrolls it.

  Say "Jarvis", wait for the listening animation, then say the command.

  BOOT button: short press = listen now (no wake word), or stop listening.
               hold 1.5 s  = record the wake word again (say it 3 times).

  Libraries: MD_Parola, MD_MAX72XX, PubSubClient, ArduinoJson (v7).
  Board: "ESP32 Dev Module", Arduino-ESP32 core 3.x.
  Copy config.example.h to config.h first.

  MQTT topics (all under jarvis/<DEVICE_ID>/):
    status     ESP -> retained JSON: online, state, templates, threshold...
    wake       ESP -> JSON when the wake word (or button) starts a session
    audio      ESP -> binary: session (u16 LE), seq (u16 LE), then 16-bit PCM 16 kHz mono
    audio/end  ESP -> JSON: session, chunks, samples, reason
    event      ESP -> JSON: enrollment progress, errors
    stt        server -> JSON: session, text, ok
    cmd        server -> JSON: {"cmd": "listen"|"stop"|"enroll"|"forget"|"sensitivity"|"brightness"|"say", ...}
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

#include "wakeword.h"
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
const int PREROLL = 1600;           // also send the 100 ms before the wake word ended

const int END_SILENCE_FRAMES = 40;  // 800 ms of quiet ends the command
const int NO_SPEECH_FRAMES = 200;   // nothing said within 4 s: give up
const int MAX_FRAMES = 500;         // 10 s max

MD_Parola matrix(HARDWARE_TYPE, CS_PIN, MAX_DEVICES);
WiFiClient net;
PubSubClient mqtt(net);
Preferences prefs;

ww::Features features;
ww::NoiseFloor noise;
// Big buffers live on the heap (allocated in setup): static RAM is too small for them.
ww::Detector *detector = nullptr;
ww::Capture *capture = nullptr;
ww::Template *scratch = nullptr;    // MAX_TEMPLATES: loading / merging templates
ww::Template *newTpl = nullptr;     // 3 new takes during enrollment

adc_continuous_handle_t adc = nullptr;
int16_t *ring = nullptr;
volatile uint32_t ringWrite = 0;    // samples written so far (wraps, used modulo RING)
volatile uint32_t adcSamples = 0;
uint32_t readPos = 0;               // next sample for the wake word
uint32_t overruns = 0;
float measuredRate = 0;

String topicBase, tStatus, tWake, tAudio, tAudioEnd, tEvent, tStt, tCmd;

enum State { IDLE, LISTENING, WAITING, ENROLLING, SHOWING };
State state = IDLE;
const char *STATE_NAMES[] = {"idle", "listening", "waiting", "enrolling", "showing"};

// session (one command)
uint16_t session = 0;
uint32_t streamPos = 0;
uint16_t chunkSeq = 0;
uint32_t streamSamples = 0;
int frames = 0, voiced = 0, quiet = 0;
uint32_t waitUntil = 0;

// enrollment
int newCount = 0, enrollWanted = 3;
bool enrollAppend = false;
uint32_t enrollDeadline = 0;

// ------------------------------------------------------------------ display
const JarvisAnim *anim = nullptr;
uint8_t animFrame = 0;
uint32_t animNext = 0;
bool textMode = false;
bool textScrolls = false;
char textBuf[200];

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

// ------------------------------------------------------------------ templates (flash)
void saveTemplates(const ww::Template *t, int n) {
  prefs.begin("jarvis", false);
  for (int i = 0; i < ww::MAX_TEMPLATES; i++) prefs.remove(("t" + String(i)).c_str());
  static int16_t blob[1 + ww::MAX_TEMPLATE_FRAMES * ww::N_FEAT];
  for (int i = 0; i < n; i++) {
    blob[0] = t[i].n;
    int k = 1;
    for (int f = 0; f < t[i].n; f++)
      for (int c = 0; c < ww::N_FEAT; c++) {
        const float v = t[i].f[f][c] * 256.0f;
        blob[k++] = (int16_t)(v > 32767 ? 32767 : (v < -32767 ? -32767 : v));
      }
    prefs.putBytes(("t" + String(i)).c_str(), blob, k * sizeof(int16_t));
  }
  prefs.putInt("n", n);
  prefs.end();
}

int readStoredTemplates(ww::Template *out) {
  static int16_t blob[1 + ww::MAX_TEMPLATE_FRAMES * ww::N_FEAT];
  prefs.begin("jarvis", true);
  const int n = prefs.getInt("n", 0);
  int ok = 0;
  for (int i = 0; i < n && i < ww::MAX_TEMPLATES; i++) {
    const size_t len = prefs.getBytes(("t" + String(i)).c_str(), blob, sizeof blob);
    if (len < 2 || blob[0] <= 0 || blob[0] > ww::MAX_TEMPLATE_FRAMES) continue;
    if (len < (size_t)(1 + blob[0] * ww::N_FEAT) * sizeof(int16_t)) continue;
    out[ok].n = blob[0];
    int k = 1;
    for (int f = 0; f < out[ok].n; f++)
      for (int c = 0; c < ww::N_FEAT; c++) out[ok].f[f][c] = blob[k++] / 256.0f;
    ok++;
  }
  prefs.end();
  return ok;
}

void loadTemplates() {
  prefs.begin("jarvis", true);
  detector->setSensitivity(prefs.getFloat("sens", 1.15f));
  prefs.end();
  detector->setTemplates(scratch, readStoredTemplates(scratch));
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
  doc["templates"] = detector->templateCount();
  doc["threshold"] = detector->threshold();
  doc["sensitivity"] = detector->sensitivity();
  const float best = detector->minScore();
  if (best < 1e8f) doc["closest"] = best;               // closest the room got to the wake word
  doc["noise_db"] = noise.floorDb();
  doc["sample_rate"] = (int)measuredRate;
  doc["overruns"] = overruns;
  doc["uptime"] = millis() / 1000;
  publishJson(tStatus, doc, true);
}

void publishEvent(const char *event, const char *detail = nullptr) {
  if (!mqtt.connected()) return;
  JsonDocument doc;
  doc["event"] = event;
  if (detail) doc["detail"] = detail;
  publishJson(tEvent, doc);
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

void startListening(const char *source, float score) {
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
  if (score >= 0) {
    doc["score"] = score;
    doc["threshold"] = detector->threshold();
  }
  publishJson(tWake, doc);
  Serial.printf("[WAKE] %s, session %u, score %.2f\n", source, session, score);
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
  doc["sample_rate"] = ww::SAMPLE_RATE;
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

void startEnroll(bool append) {
  enrollAppend = append && detector->templateCount() <= ww::MAX_TEMPLATES - 3;
  newCount = 0;
  enrollWanted = 3;
  capture->start();
  enrollDeadline = millis() + 15000;
  state = ENROLLING;
  showText("SAY 1/3", false);
  publishEvent("enroll_start", enrollAppend ? "append" : "replace");
  publishStatus();
  Serial.println("[ENROLL] say the wake word 3 times, with a pause between");
}

void finishEnroll() {
  ww::Template *all = scratch;
  int n = enrollAppend ? readStoredTemplates(all) : 0;   // appending: keep the old takes
  for (int i = 0; i < newCount && n < ww::MAX_TEMPLATES; i++) all[n++] = newTpl[i];
  saveTemplates(all, n);
  detector->setTemplates(all, n);
  detector->reset();
  char msg[64];
  snprintf(msg, sizeof msg, "%d takes, threshold %.2f", n, detector->threshold());
  publishEvent("enroll_done", msg);
  Serial.printf("[ENROLL] done: %s\n", msg);
  showText("OK!", false);
  state = SHOWING;
  waitUntil = millis() + 1200;
  publishStatus();
}

void onFrame(const float *f, bool speech, bool still) {
  const bool fired = detector->feed(f, speech);
  switch (state) {
    case IDLE:
    case SHOWING:
      if (fired) startListening("voice", detector->lastScore() < 1e8f ? detector->lastScore() : -1);
      break;
    case LISTENING:
      frames++;
      if (speech) voiced++;
      quiet = still ? 0 : quiet + 1;
      if (voiced >= 5 && quiet >= END_SILENCE_FRAMES) stopListening("silence");
      else if (voiced < 5 && frames >= NO_SPEECH_FRAMES) stopListening("no_speech");
      else if (frames >= MAX_FRAMES) stopListening("max_length");
      break;
    case ENROLLING: {
      const ww::Capture::Result r = capture->feed(f, speech, still);
      if (r == ww::Capture::DONE) {
        newTpl[newCount++] = capture->result();
        char ev[32];
        snprintf(ev, sizeof ev, "%d/%d (%.2f s)", newCount, enrollWanted, capture->result().n * 0.02f);
        publishEvent("enroll_take", ev);
        if (newCount >= enrollWanted) { finishEnroll(); break; }
        char t[12];
        snprintf(t, sizeof t, "SAY %d/3", newCount + 1);
        showText(t, false);
        capture->start();
        enrollDeadline = millis() + 15000;
      } else if (r == ww::Capture::TOO_LONG) {
        publishEvent("enroll_retry", "too long: say only the wake word");
        showText("LONG", false);
        capture->start();
      } else if (r == ww::Capture::TOO_SHORT) {
        capture->start();                                // a click or a clap: ignore it
      }
      break;
    }
    default:
      break;
  }
}

void processAudio() {
  float f[ww::N_FEAT], e;
  int16_t hop[ww::HOP];
  while (ringWrite - readPos >= (uint32_t)ww::HOP) {
    if (ringWrite - readPos > RING - 2 * ww::HOP) {     // fell behind: skip ahead
      readPos = ringWrite - ww::HOP;
      overruns++;
    }
    for (int i = 0; i < ww::HOP; i++) hop[i] = ring[(readPos + i) % RING];
    readPos += ww::HOP;
    features.push(hop, f, &e);
    noise.update(e);
    onFrame(f, noise.isSpeech(e), noise.stillSpeech(e));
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
    showText(ok && *text ? text : "?", ok && *text);
    state = SHOWING;
    waitUntil = millis() + (ok && *text ? 30000 : 1500);  // scrolling ends it earlier
    publishStatus();
    return;
  }
  if (t != tCmd) return;
  const String cmd = doc["cmd"] | "";
  if (cmd == "listen" && state == IDLE) startListening("server", -1);
  else if (cmd == "stop") stopListening("server");
  else if (cmd == "enroll" && state != LISTENING) startEnroll(doc["append"] | false);
  else if (cmd == "forget") {
    saveTemplates(nullptr, 0);
    detector->setTemplates(nullptr, 0);
    publishEvent("forgotten");
    publishStatus();
  } else if (cmd == "sensitivity") {
    detector->setSensitivity(doc["value"] | 1.15f);
    prefs.begin("jarvis", false);
    prefs.putFloat("sens", detector->sensitivity());
    prefs.end();
    publishStatus();
  } else if (cmd == "brightness") {
    matrix.setIntensity(constrain((int)(doc["value"] | 2), 0, 15));
  } else if (cmd == "say") {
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
  static bool longDone = false;
  const bool down = digitalRead(BOOT_BUTTON) == LOW;
  if (down && !downAt) { downAt = millis(); longDone = false; }
  if (down && downAt && !longDone && millis() - downAt > 1500) {
    longDone = true;
    if (state != LISTENING) startEnroll(false);
  }
  if (!down && downAt) {
    const uint32_t held = millis() - downAt;
    downAt = 0;
    if (longDone || held < 30) return;
    if (state == LISTENING) stopListening("button");
    else if (state == IDLE || state == SHOWING) startListening("button", -1);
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
  tEvent = topicBase + "event";
  tStt = topicBase + "stt";
  tCmd = topicBase + "cmd";

  ring = (int16_t *)calloc(RING, sizeof(int16_t));
  detector = new ww::Detector();
  capture = new ww::Capture();
  scratch = new ww::Template[ww::MAX_TEMPLATES];
  newTpl = new ww::Template[3];
  if (!ring || !detector || !capture || !scratch || !newTpl) {
    showText("NO MEM", false);
    matrix.displayAnimate();
    Serial.println("[ERR] not enough memory");
    while (true) delay(1000);
  }

  loadTemplates();
  Serial.printf("[WAKE WORD] %d takes stored, threshold %.2f\n", detector->templateCount(), detector->threshold());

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

  if (detector->templateCount() == 0) {
    showText("Hold BOOT to teach me my name", true);
    state = SHOWING;
    waitUntil = millis() + 30000;
  } else {
    setState(IDLE);
  }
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
  if (state == ENROLLING && millis() > enrollDeadline) {
    publishEvent("enroll_timeout");
    if (newCount >= 2) { enrollWanted = newCount; finishEnroll(); }   // 2 takes are enough
    else { loadTemplates(); showText("TIMEOUT", false); state = SHOWING; waitUntil = millis() + 1500; }
  }

  static uint32_t lastStatus = 0;
  if (millis() - lastStatus > 10000) { lastStatus = millis(); publishStatus(); }
}

/*
  Jarvis: record on the ESP32, listen on the PC

  Press BOOT (or the PC script sends 'r'):
    matrix shows 3..2..1 then REC -> records 3 s from the KY-038
    -> sends the audio over the USB cable to the PC
    -> the PC script (listen.ps1) saves it as a .wav and plays it on the PC speakers

  Wiring used: KY-038 AO -> GPIO34, MAX7219 DIN 23 / CLK 18 / CS 19.
  The speaker on GPIO25 is NOT used here (it's kept silent at 0 V).
*/

#include <MD_Parola.h>
#include <MD_MAX72xx.h>
#include <SPI.h>
#include <esp_heap_caps.h>

#define HARDWARE_TYPE MD_MAX72XX::FC16_HW   // same as in hardware_test
#define MAX_DEVICES   4
#define CS_PIN        19
MD_Parola matrix(HARDWARE_TYPE, CS_PIN, MAX_DEVICES);

#define MIC_PIN      34
#define SPEAKER_PIN  25
#define BOOT_BUTTON  0
#define SAMPLE_RATE  16000
#define RECORD_MS    3000
#define BAUD         921600
#define TARGET_PEAK  20000
#define MAX_GAIN     40.0f

int16_t *audio = nullptr;
size_t nSamples = 0;

void showText(const char *t) {
  matrix.displayClear();
  matrix.setTextAlignment(PA_CENTER);
  matrix.print(t);
}

void recordAndSend() {
  showText("3");  delay(400);
  showText("2");  delay(400);
  showText("1");  delay(400);
  showText("REC");
  Serial.println("[REC] Talk now...");

  const uint32_t period = 1000000UL / SAMPLE_RATE;
  uint32_t start = micros(), next = start;
  for (size_t i = 0; i < nSamples; i++) {
    while ((int32_t)(micros() - next) < 0) { }
    next += period;
    audio[i] = analogRead(MIC_PIN);
  }
  float realRate = nSamples * 1e6f / (micros() - start);

  long sum = 0;
  int lo = 4095, hi = 0, clipped = 0;
  for (size_t i = 0; i < nSamples; i++) {
    int v = audio[i];
    sum += v; lo = min(lo, v); hi = max(hi, v);
    if (v <= 5 || v >= 4090) clipped++;
  }
  int mean = sum / nSamples;

  // Remove the resting level + gentle high-pass, then normalise the volume
  float prevIn = 0, prevOut = 0, peak = 1;
  for (size_t i = 0; i < nSamples; i++) {
    float x = (float)(audio[i] - mean);
    float y = 0.97f * (prevOut + x - prevIn);
    prevIn = x; prevOut = y;
    audio[i] = (int16_t)constrain(y, -32767.0f, 32767.0f);
    peak = max(peak, fabsf(y));
  }
  float gain = min(TARGET_PEAK / peak, MAX_GAIN);
  for (size_t i = 0; i < nSamples; i++)
    audio[i] = (int16_t)constrain(audio[i] * gain, -32767.0f, 32767.0f);

  Serial.printf("[REC] done. real rate=%.0f Hz  avg=%d  min=%d  max=%d  swing=%d  clipped=%.1f%%  gain=x%.1f\n",
                realRate, mean, lo, hi, hi - lo, 100.0f * clipped / nSamples, gain);

  // Send to the PC: a text header, the raw 16-bit samples, then END
  showText("SEND");
  Serial.printf("AUDIO %u %u\n", (unsigned)nSamples, (unsigned)SAMPLE_RATE);
  Serial.write((uint8_t *)audio, nSamples * sizeof(int16_t));
  Serial.flush();
  Serial.println();
  Serial.println("END");
  showText("READY");
}

void setup() {
  // Keep the speaker pin quiet: a bare speaker must not get a clock signal
  pinMode(SPEAKER_PIN, OUTPUT);
  digitalWrite(SPEAKER_PIN, LOW);

  Serial.begin(BAUD);
  delay(300);
  Serial.println("\n=== Jarvis record -> PC ===");

  matrix.begin();
  matrix.setIntensity(2);
  showText("READY");

  analogReadResolution(12);
  analogRead(MIC_PIN);                          // set the pin up first...
  analogSetPinAttenuation(MIC_PIN, ADC_11db);   // ...then the 0-3.3 V range
  pinMode(BOOT_BUTTON, INPUT_PULLUP);

  size_t want = (size_t)SAMPLE_RATE * RECORD_MS / 1000;
  size_t fits = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) / sizeof(int16_t);
  nSamples = min(want, fits > 4096 ? fits - 4096 : 0);
  audio = (int16_t *)malloc(nSamples * sizeof(int16_t));
  if (!audio || nSamples == 0) {
    Serial.println("[ERR] not enough memory");
    showText("NO MEM");
    while (true) delay(1000);
  }
  Serial.printf("[OK] %.1f s per recording. Press BOOT or send 'r'.\n", (float)nSamples / SAMPLE_RATE);
}

void loop() {
  bool go = false;
  if (digitalRead(BOOT_BUTTON) == LOW) {
    delay(30);
    if (digitalRead(BOOT_BUTTON) == LOW) {
      go = true;
      while (digitalRead(BOOT_BUTTON) == LOW) delay(10);
    }
  }
  while (Serial.available()) {
    char c = Serial.read();
    if (c == 'r' || c == 'R') go = true;
  }
  if (go) recordAndSend();
  delay(10);
}

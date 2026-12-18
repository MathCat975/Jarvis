// PC test bench for wakeword.cpp: the exact code that runs on the ESP32.
//
// Build (from src/esp/jarvis_node):
//   g++ -O2 -std=c++17 -I. test/ww_test.cpp wakeword.cpp -o test/ww_test
// Run:
//   test/ww_test [--sens 1.3] enroll1.wav enroll2.wav enroll3.wav -- test1.wav test2.wav ...
// WAV files: 16 kHz, 16-bit, mono (like the ESP32 recordings).
// Prints each enrollment take, the threshold, then every detection per test file.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "wakeword.h"

static std::vector<int16_t> readWav(const char *path) {
  std::vector<int16_t> out;
  FILE *f = fopen(path, "rb");
  if (!f) { fprintf(stderr, "can't open %s\n", path); exit(1); }
  char id[4];
  uint32_t size;
  fseek(f, 12, SEEK_SET);                                   // skip RIFF....WAVE
  while (fread(id, 1, 4, f) == 4 && fread(&size, 4, 1, f) == 1) {
    if (memcmp(id, "fmt ", 4) == 0) {
      uint16_t fmt, ch, bits;
      uint32_t rate;
      fread(&fmt, 2, 1, f); fread(&ch, 2, 1, f); fread(&rate, 4, 1, f);
      fseek(f, 6, SEEK_CUR); fread(&bits, 2, 1, f);
      if (fmt != 1 || ch != 1 || rate != 16000 || bits != 16) {
        fprintf(stderr, "%s: need 16 kHz 16-bit mono PCM\n", path); exit(1);
      }
      fseek(f, size - 16, SEEK_CUR);
    } else if (memcmp(id, "data", 4) == 0) {
      out.resize(size / 2);
      fread(out.data(), 2, out.size(), f);
      break;
    } else {
      fseek(f, size, SEEK_CUR);
    }
  }
  fclose(f);
  return out;
}

int main(int argc, char **argv) {
  float sens = 1.15f;
  std::vector<std::string> enroll, tests;
  bool afterDash = false;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--sens") && i + 1 < argc) { sens = (float)atof(argv[++i]); continue; }
    if (!strcmp(argv[i], "--")) { afterDash = true; continue; }
    (afterDash ? tests : enroll).push_back(argv[i]);
  }

  static ww::Features feat;
  static ww::Template tpl[ww::MAX_TEMPLATES];
  int nTpl = 0;
  float ceps[ww::N_FEAT], e;

  for (auto &path : enroll) {
    auto pcm = readWav(path.c_str());
    feat.reset();
    ww::NoiseFloor noise;
    static ww::Capture cap;
    cap.start();
    int res = 0;
    size_t i;
    for (i = 0; i + ww::HOP <= pcm.size(); i += ww::HOP) {
      feat.push(&pcm[i], ceps, &e);
      noise.update(e);
      if (i < 10 * ww::HOP) continue;                         // let the noise floor settle
      res = cap.feed(ceps, noise.isSpeech(e), noise.stillSpeech(e));
      if (res != ww::Capture::BUSY) break;
    }
    const char *what = res == 1 ? "ok" : res == -1 ? "TOO SHORT" : res == -2 ? "TOO LONG" : "no speech";
    printf("enroll %-40s %s, %d frames (%.2f s), floor %.1f dB\n", path.c_str(), what,
           cap.result().n, cap.result().n * 0.02f, noise.floorDb());
    if (res == 1 && nTpl < ww::MAX_TEMPLATES) tpl[nTpl++] = cap.result();
  }

  static ww::Detector det;
  det.setSensitivity(sens);
  det.setTemplates(tpl, nTpl);
  printf("templates %d  spread %.2f  sensitivity %.2f  threshold %.2f\n\n", det.templateCount(),
         det.spread(), det.sensitivity(), det.threshold());

  for (auto &path : tests) {
    auto pcm = readWav(path.c_str());
    feat.reset();
    det.reset();
    ww::NoiseFloor noise;
    int hits = 0;
    float best = 1e9f;
    std::string times;
    for (size_t i = 0; i + ww::HOP <= pcm.size(); i += ww::HOP) {
      feat.push(&pcm[i], ceps, &e);
      noise.update(e);
      const bool fired = det.feed(ceps, noise.isSpeech(e));
      if (det.lastScore() < best) best = det.lastScore();
      if (fired) {
        hits++;
        char buf[32];
        snprintf(buf, sizeof buf, " %.2fs", (i + ww::HOP) / 16000.0f);
        times += buf;
      }
    }
    printf("%-48s hits %d  best %6.2f  (thr %.2f)%s\n", path.c_str(), hits, best, det.threshold(),
           times.c_str());
  }
  return 0;
}

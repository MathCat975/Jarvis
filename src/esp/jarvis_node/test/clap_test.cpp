// PC test bench for clap.cpp: the exact code that runs on the ESP32.
//
// Build (from src/esp/jarvis_node):
//   g++ -O2 -std=c++17 -I. test/clap_test.cpp clap.cpp -o test/clap_test
// Run:
//   test/clap_test [--db 20] file1.wav file2.wav ...
// WAV files: 16 kHz, 16-bit, mono (like the ESP32 recordings).
// Prints, per file, when a double clap was detected and how loud the claps were.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "clap.h"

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
      if (fread(&fmt, 2, 1, f) != 1 || fread(&ch, 2, 1, f) != 1 || fread(&rate, 4, 1, f) != 1) break;
      fseek(f, 6, SEEK_CUR);
      if (fread(&bits, 2, 1, f) != 1) break;
      if (fmt != 1 || ch != 1 || rate != 16000 || bits != 16) {
        fprintf(stderr, "%s: need 16 kHz 16-bit mono PCM\n", path); exit(1);
      }
      fseek(f, size - 16, SEEK_CUR);
    } else if (memcmp(id, "data", 4) == 0) {
      out.resize(size / 2);
      out.resize(fread(out.data(), 2, out.size(), f));
      break;
    } else {
      fseek(f, size, SEEK_CUR);
    }
  }
  fclose(f);
  return out;
}

int main(int argc, char **argv) {
  float db = 20;
  std::vector<std::string> files;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--db") && i + 1 < argc) { db = (float)atof(argv[++i]); continue; }
    files.push_back(argv[i]);
  }
  static clap::Detector det;
  for (auto &path : files) {
    auto pcm = readWav(path.c_str());
    det.reset();
    det.setLoudness(db);
    int hits = 0;
    float loudest = -1;
    std::string times;
    for (size_t i = 0; i + clap::HOP <= pcm.size(); i += clap::HOP) {
      if (det.push(&pcm[i])) {
        hits++;
        char buf[32];
        snprintf(buf, sizeof buf, " %.2fs", (i + clap::HOP) / 16000.0f);
        times += buf;
      }
      const float l = det.loudestClap();
      if (l > loudest) loudest = l;
    }
    printf("%-44s double claps %d  single claps %d  loudest %+.1f dB%s\n", path.c_str(), hits,
           det.claps(), loudest, times.c_str());
  }
  return 0;
}

/*
  Wake word on the ESP32: template matching (MFCC + DTW).

  How it works
  - Every 20 ms the audio (16 kHz, 16-bit) becomes one small vector of 12
    numbers that describe the shape of the sound (MFCC, like a fingerprint
    of the vowel/consonant being said). Loudness is left out on purpose.
  - Enrollment: you say the wake word 3 times; each take is cut to the part
    where you speak and stored as a "template" (a list of vectors).
  - Detection: after each new frame, every template is compared with the
    last ~1.5 s of audio using DTW (dynamic time warping), which lines up
    two sequences even if one is said faster than the other. A low distance
    means "this just sounded like the wake word".
  - The threshold comes from the enrollment itself: how far apart your 3
    takes are from each other, times a sensitivity factor.

  No training dataset and no neural network: it fits in a plain ESP32
  (no PSRAM), and since templates are recorded through the same KY-038 mic,
  the mic's poor sound is the same at enrollment and detection.

  Plain C++ (no Arduino include) so the same file is tested on the PC:
  see src/esp/jarvis_node/test/.
*/
#pragma once
#include <stdint.h>

namespace ww {

constexpr int SAMPLE_RATE = 16000;
constexpr int FRAME_LEN = 400;            // 25 ms analysis window
constexpr int HOP = 320;                  // 20 ms between frames -> 50 frames/s
constexpr int FFT_N = 512;
constexpr int N_MELS = 24;
constexpr int N_CEPS = 12;                // c1..c12 (c0 = loudness, dropped)
#ifndef WW_DELTA
#define WW_DELTA 0
#endif
constexpr int N_FEAT = N_CEPS * (1 + WW_DELTA);
constexpr int MAX_TEMPLATES = 6;           // e.g. 3 takes each for 2 people
constexpr int MAX_TEMPLATE_FRAMES = 60;   // 1.2 s
constexpr int MIN_TEMPLATE_FRAMES = 12;   // 0.24 s
constexpr int HISTORY = 100;              // frames kept for matching (2 s)

struct Template {
  int16_t n = 0;                          // number of frames used
  float f[MAX_TEMPLATE_FRAMES][N_FEAT];
};

// Audio -> one feature vector per HOP samples.
class Features {
 public:
  Features();
  void reset();
  // Give exactly HOP new samples. Fills ceps[N_FEAT] and the frame's
  // loudness in dB (relative, only compared with the noise floor).
  void push(const int16_t *hop, float *ceps, float *energyDb);

 private:
  int16_t buf_[FRAME_LEN];
  float re_[FFT_N], im_[FFT_N];
  float noiseMel_[N_MELS];
  float past_[2][N_CEPS];
};

// Tracks the background noise level so "speech" means "louder than the room".
class NoiseFloor {
 public:
  void reset() { floor_ = -1; }
  void update(float energyDb);
  bool isSpeech(float energyDb) const { return floor_ >= 0 && energyDb > floor_ + marginDb; }
  // Lower bar to decide speech is still going on (keeps quiet word endings like "-vis").
  bool stillSpeech(float energyDb) const { return floor_ >= 0 && energyDb > floor_ + marginDb - 3; }
  float floorDb() const { return floor_; }
  float marginDb = 6.0f;                  // KY-038: speech is only ~13 dB over its noise

 private:
  float floor_ = -1;
};

// Records one take of the wake word for enrollment.
class Capture {
 public:
  enum Result { BUSY = 0, DONE = 1, TOO_SHORT = -1, TOO_LONG = -2 };
  void start();
  // start = loud enough to start a take (isSpeech), still = loud enough to go on (stillSpeech)
  Result feed(const float *ceps, bool start, bool still);
  const Template &result() const { return tpl_; }

 private:
  static constexpr int PRE = 3;           // frames kept before speech starts
  static constexpr int END_SILENCE = 15;  // 300 ms of silence ends the take
  Template tpl_;
  float pre_[PRE][N_FEAT];
  int preCount_ = 0, speechRun_ = 0, silence_ = 0;
  bool recording_ = false;
};

class Detector {
 public:
  Detector();
  void reset();
  // Templates are copied. Sets the threshold from how close they are to each other.
  void setTemplates(const Template *t, int n);
  void setSensitivity(float s);           // 1.0 = strict ... 1.5 = loose (default 1.15)
  float sensitivity() const { return sensitivity_; }
  float threshold() const { return threshold_; }
  float spread() const { return spread_; }
  int templateCount() const { return nTemplates_; }

  // Give every frame. Returns true once when the wake word has just been said.
  bool feed(const float *ceps, bool speech);
  float lastScore() const { return lastScore_; }   // best (lowest) score of the last check
  float minScore();                                // lowest score since the last call

  // Distance between a template and the end of a sequence of frames
  // (free start, fixed end). Lower = more alike. *matchLen = frames matched.
  static float match(const Template &t, const float (*seq)[N_FEAT], int len, int *matchLen);

 private:
  void recalc();

  Template tpl_[MAX_TEMPLATES];
  int nTemplates_ = 0;
  float sensitivity_ = 1.15f, spread_ = 0, threshold_ = 0;

  float hist_[2 * HISTORY][N_FEAT];       // each frame written twice: always contiguous
  bool speech_[2 * HISTORY];
  int head_ = 0, count_ = 0, sinceSpeech_ = 1000, cooldown_ = 0, tick_ = 0;
  float lastScore_ = 1e9f, minScore_ = 1e9f, pendingScore_ = 0;
  bool pending_ = false;
};

}  // namespace ww

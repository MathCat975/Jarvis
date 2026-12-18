/*
  Wake-up on a double clap, on the ESP32.

  A clap is a sound that
    - jumps very fast (in ~4 ms) far above the room noise (+20 dB by default),
    - comes out of silence (the 20 ms before are calm),
    - and is over quickly (back near the room noise in under 60 ms).
  Speech is quieter on the KY-038 (at most ~+19 dB in our recordings) and its
  vowels last longer, so it doesn't pass. Two such claps 0.12 to 0.6 s apart,
  with no talking between them and 100 ms of calm after, wake Jarvis up.

  Measured on the KY-038 recording audio/raw/clap.wav (3 double claps):
  claps peak at +20 to +39 dB above the room noise and decay in 20-60 ms.

  The same class also gives the 20 ms speech level used to detect when the
  command is over (isSpeech / stillSpeech).

  Plain C++ (no Arduino include), so it is tested on the PC: see test/.
*/
#pragma once
#include <stdint.h>

namespace clap {

constexpr int SAMPLE_RATE = 16000;
constexpr int BLOCK = 64;                 // 4 ms: claps are that sharp
constexpr int HOP = 320;                  // feed 20 ms at a time (5 blocks)

class Detector {
 public:
  Detector() { reset(); }
  void reset();

  // Give exactly HOP samples. Returns true when a double clap just ended.
  bool push(const int16_t *hop);

  // How loud a clap must be, in dB above the room noise (default 20).
  // Lower = claps from further away work, but loud words may trigger it.
  void setLoudness(float db);
  float loudness() const { return onsetDb_; }

  // Last 20 ms of sound, for "is the person still talking?"
  float frameDb() const { return frameDb_; }
  float floorDb() const { return frameFloor_; }
  bool isSpeech() const { return frameFloor_ >= 0 && frameDb_ > frameFloor_ + 6; }
  bool stillSpeech() const { return frameFloor_ >= 0 && frameDb_ > frameFloor_ + 3; }

  // Diagnostics: loudest single clap since the last call (dB above the noise), -1 if none.
  float loudestClap();
  int claps() const { return clapCount_; }  // single claps heard since reset

 private:
  bool block(float e);

  enum State { WAIT_FIRST, IN_CLAP1, GAP, IN_CLAP2, AFTER2, TOO_LOUD, COOLDOWN };
  State state_ = WAIT_FIRST;
  float onsetDb_ = 20.0f;
  float floor_ = -1;                      // room noise, per 4 ms block
  float prev_[5];                         // last 5 blocks, for the "sudden jump" test
  int prevN_ = 0, prevI_ = 0;
  uint32_t t_ = 0;                        // time in blocks
  uint32_t clapStart_ = 0, firstStart_ = 0, quietBlocks_ = 0, until_ = 0, loudRun_ = 0;
  float peak_ = 0, loudest_ = -1;
  int clapCount_ = 0;
  bool counted_ = false;

  float frameDb_ = 0, frameFloor_ = -1;
};

}  // namespace clap

// Double-clap detector. See clap.h.
#include "clap.h"

#include <math.h>

namespace clap {

namespace {
constexpr float RISE_DB = 10.0f;     // jump over the previous 20 ms: a clap has no build-up
constexpr float END_DB = 10.0f;      // a clap is over when it's back under noise + 10 dB
constexpr int END_BLOCKS = 2;        // ... for 8 ms
constexpr float CALM_DB = 10.0f;     // the 16 ms before a clap must stay under noise + 10 dB
constexpr float ECHO_DB = 15.0f;     // a bump this loud right after a clap is its echo
constexpr int MAX_CLAP = 20;         // 80 ms (echo included): longer is a syllable, not a clap
constexpr float TALK_DB = 14.0f;     // above the room reverb of a clap (~+10 dB)
constexpr int GAP_LOUD = 3;          // 12 ms over TALK_DB between/after the claps = talking
constexpr int AFTER = 25;            // 100 ms of calm after the 2nd clap before waking up
constexpr int MIN_GAP = 30;          // 120 ms between the two claps' starts (closer = echo)
constexpr int MAX_GAP = 150;         // 600 ms: "two quick claps"
constexpr int RESET_QUIET = 25;      // 100 ms of quiet after a non-clap noise
constexpr int COOLDOWN = 125;        // 500 ms after a double clap
}  // namespace

void Detector::reset() {
  state_ = WAIT_FIRST;
  floor_ = frameFloor_ = -1;
  prevN_ = prevI_ = 0;
  t_ = clapStart_ = firstStart_ = quietBlocks_ = until_ = 0;
  loudest_ = -1;
  clapCount_ = 0;
}

void Detector::setLoudness(float db) { onsetDb_ = db < 8 ? 8 : (db > 40 ? 40 : db); }

float Detector::loudestClap() {
  const float l = loudest_;
  loudest_ = -1;
  return l;
}

bool Detector::push(const int16_t *hop) {
  float mean = 0;
  for (int i = 0; i < HOP; i++) mean += hop[i];
  mean /= HOP;

  bool fired = false;
  float frameEnergy = 0;
  for (int b = 0; b < HOP / BLOCK; b++) {
    float e = 0;
    for (int i = 0; i < BLOCK; i++) {
      const float x = hop[b * BLOCK + i] - mean;
      e += x * x;
    }
    e /= BLOCK;
    frameEnergy += e;
    if (block(10.0f * log10f(e + 1.0f))) fired = true;
  }

  frameDb_ = 10.0f * log10f(frameEnergy / (HOP / BLOCK) + 1.0f);
  if (frameFloor_ < 0) frameFloor_ = frameDb_;
  else if (frameDb_ < frameFloor_) frameFloor_ += 0.3f * (frameDb_ - frameFloor_);
  else frameFloor_ += 0.003f * (frameDb_ - frameFloor_);
  return fired;
}

bool Detector::block(float e) {
  t_++;
  if (floor_ < 0) floor_ = e;
  else if (e < floor_) floor_ += 0.3f * (e - floor_);                  // quiet: follow fast
  else if (state_ == WAIT_FIRST) floor_ += 0.002f * (e - floor_);      // rise slowly, never on claps

  // Level 4 to 20 ms ago. The last 4 ms are left out: a clap's attack can
  // straddle two blocks, and its first half is not "the silence before".
  float before = 0;
  const int newest = (prevI_ + 4) % 5;
  for (int i = 0; i < 5; i++)
    if (i != newest) before += prev_[i];
  before /= 4;
  const bool loud = e > floor_ + onsetDb_;
  // A clap comes out of silence: sharp jump, and the 20 ms before were calm
  // (a loud syllable in the middle of a sentence has speech right before it).
  const bool sharp = loud && prevN_ == 5 && e - before >= RISE_DB && before < floor_ + CALM_DB;
  const bool quiet = e < floor_ + END_DB;
  prev_[prevI_] = e;
  prevI_ = (prevI_ + 1) % 5;
  if (prevN_ < 5) prevN_++;

  switch (state_) {
    case WAIT_FIRST:
      if (sharp) {
        state_ = IN_CLAP1;
        clapStart_ = t_;
        peak_ = e;
        quietBlocks_ = 0;
        counted_ = false;
      } else if (loud) {
        state_ = TOO_LOUD;                  // loud but no sharp attack: a voice, music...
        quietBlocks_ = 0;
      }
      break;

    case IN_CLAP1:
    case IN_CLAP2:
      if (e > peak_) peak_ = e;
      quietBlocks_ = quiet ? quietBlocks_ + 1 : 0;
      if (quietBlocks_ >= END_BLOCKS) {     // short and sharp: that was a clap
        if (!counted_) { clapCount_++; counted_ = true; }   // echoes don't count again
        if (peak_ - floor_ > loudest_) loudest_ = peak_ - floor_;
        if (state_ == IN_CLAP1) {
          state_ = GAP;
          firstStart_ = clapStart_;
        } else {
          state_ = AFTER2;                  // wait: is someone talking right after?
          until_ = t_ + AFTER;
        }
        loudRun_ = 0;
      } else if (t_ - clapStart_ > MAX_CLAP) {
        state_ = TOO_LOUD;                  // lasted too long: not a clap
        quietBlocks_ = 0;
      }
      break;

    case GAP:
      if (e > floor_ + ECHO_DB && t_ - firstStart_ < MIN_GAP) {
        state_ = IN_CLAP1;                  // the room's echo of the first clap: same clap
        clapStart_ = firstStart_;
        quietBlocks_ = 0;
      } else if (t_ - firstStart_ > MAX_GAP) {
        state_ = WAIT_FIRST;                // too slow: start over
      } else if (sharp) {
        state_ = IN_CLAP2;
        clapStart_ = t_;
        peak_ = e;
        quietBlocks_ = 0;
        counted_ = false;
      } else if (e > floor_ + TALK_DB && ++loudRun_ >= GAP_LOUD) {
        state_ = TOO_LOUD;                  // someone talking between the claps
        quietBlocks_ = 0;
      } else if (e <= floor_ + TALK_DB) {
        loudRun_ = 0;
      }
      break;

    case AFTER2:
      if (e > floor_ + ECHO_DB && t_ - clapStart_ < MIN_GAP) {
        state_ = IN_CLAP2;                  // echo of the second clap
        quietBlocks_ = 0;
        break;
      }
      if (sharp || (e > floor_ + TALK_DB && ++loudRun_ >= GAP_LOUD)) {
        state_ = TOO_LOUD;                  // a 3rd clap or speech: applause, a sentence...
        quietBlocks_ = 0;
      } else if (e <= floor_ + TALK_DB) {
        loudRun_ = 0;
      }
      if (state_ == AFTER2 && t_ >= until_) {
        state_ = COOLDOWN;
        until_ = t_ + COOLDOWN;
        return true;
      }
      break;

    case TOO_LOUD:
      quietBlocks_ = quiet ? quietBlocks_ + 1 : 0;
      if (quietBlocks_ >= RESET_QUIET) state_ = WAIT_FIRST;
      break;

    case COOLDOWN:
      if (t_ >= until_) state_ = WAIT_FIRST;
      break;
  }
  return false;
}

}  // namespace clap

// Wake word: features (MFCC) + template matching (DTW). See wakeword.h.
#include "wakeword.h"

#include <math.h>
#include <string.h>

namespace ww {

namespace {

constexpr float PI_F = 3.14159265358979f;
constexpr float MEL_LO_HZ = 60.0f;
#ifndef WW_MEL_HI
#define WW_MEL_HI 3500.0f
#endif
#ifndef WW_LIFTER
#define WW_LIFTER 0.0f
#endif
#ifndef WW_NF_K
#define WW_NF_K 4.0f
#endif
#ifndef WW_DELTA_W
#define WW_DELTA_W 1.0f
#endif
#ifndef WW_TAIL
#define WW_TAIL 0
#endif
constexpr float MEL_HI_HZ = WW_MEL_HI;      // the KY-038 has almost nothing above ~2 kHz
constexpr float PRE_EMPHASIS = 0.97f;
constexpr float LIFTER = WW_LIFTER;
constexpr float DEFAULT_SPREAD = 9.0f;    // used when only one template exists

float g_window[FRAME_LEN];
float g_cos[FFT_N / 2], g_sin[FFT_N / 2];
uint16_t g_rev[FFT_N];
float g_melLo[N_MELS], g_melMid[N_MELS], g_melHi[N_MELS];   // in FFT bins
float g_dct[N_CEPS][N_MELS];
bool g_ready = false;

float hzToMel(float f) { return 2595.0f * log10f(1.0f + f / 700.0f); }
float melToHz(float m) { return 700.0f * (powf(10.0f, m / 2595.0f) - 1.0f); }

void initTables() {
  if (g_ready) return;
  for (int i = 0; i < FRAME_LEN; i++)
    g_window[i] = 0.54f - 0.46f * cosf(2 * PI_F * i / (FRAME_LEN - 1));   // Hamming
  for (int i = 0; i < FFT_N / 2; i++) {
    g_cos[i] = cosf(2 * PI_F * i / FFT_N);
    g_sin[i] = -sinf(2 * PI_F * i / FFT_N);
  }
  int bits = 0;
  while ((1 << bits) < FFT_N) bits++;
  for (int i = 0; i < FFT_N; i++) {
    int r = 0;
    for (int b = 0; b < bits; b++)
      if (i & (1 << b)) r |= 1 << (bits - 1 - b);
    g_rev[i] = (uint16_t)r;
  }
  const float lo = hzToMel(MEL_LO_HZ), hi = hzToMel(MEL_HI_HZ);
  const float toBin = (float)FFT_N / SAMPLE_RATE;
  for (int m = 0; m < N_MELS; m++) {
    g_melLo[m] = melToHz(lo + (hi - lo) * m / (N_MELS + 1)) * toBin;
    g_melMid[m] = melToHz(lo + (hi - lo) * (m + 1) / (N_MELS + 1)) * toBin;
    g_melHi[m] = melToHz(lo + (hi - lo) * (m + 2) / (N_MELS + 1)) * toBin;
  }
  const float norm = sqrtf(2.0f / N_MELS);
  for (int k = 0; k < N_CEPS; k++) {
    const int n = k + 1;                                     // skip c0
    const float lift = LIFTER > 0 ? 1.0f + (LIFTER / 2) * sinf(PI_F * n / LIFTER) : 1.0f;
    for (int m = 0; m < N_MELS; m++)
      g_dct[k][m] = lift * norm * cosf(PI_F * n * (m + 0.5f) / N_MELS);
  }
  g_ready = true;
}

// In-place radix-2 FFT.
void fft(float *re, float *im) {
  for (int i = 0; i < FFT_N; i++) {
    const int j = g_rev[i];
    if (j > i) {
      float t = re[i]; re[i] = re[j]; re[j] = t;
      t = im[i]; im[i] = im[j]; im[j] = t;
    }
  }
  for (int len = 2; len <= FFT_N; len <<= 1) {
    const int half = len / 2, step = FFT_N / len;
    for (int i = 0; i < FFT_N; i += len) {
      for (int k = 0; k < half; k++) {
        const float wr = g_cos[k * step], wi = g_sin[k * step];
        const int a = i + k, b = a + half;
        const float tr = re[b] * wr - im[b] * wi;
        const float ti = re[b] * wi + im[b] * wr;
        re[b] = re[a] - tr; im[b] = im[a] - ti;
        re[a] += tr;        im[a] += ti;
      }
    }
  }
}

inline float dist(const float *a, const float *b) {
  float s = 0;
  for (int k = 0; k < N_FEAT; k++) {
    const float d = a[k] - b[k];
    s += d * d;
  }
  return sqrtf(s);
}

}  // namespace

// ---------------------------------------------------------------- Features

Features::Features() { reset(); }

void Features::reset() {
  initTables();
  memset(buf_, 0, sizeof buf_);
  memset(past_, 0, sizeof past_);
  for (int m = 0; m < N_MELS; m++) noiseMel_[m] = -1;
}

void Features::push(const int16_t *hop, float *ceps, float *energyDb) {
  memmove(buf_, buf_ + HOP, (FRAME_LEN - HOP) * sizeof(int16_t));
  memcpy(buf_ + FRAME_LEN - HOP, hop, HOP * sizeof(int16_t));

  float mean = 0;
  for (int i = 0; i < FRAME_LEN; i++) mean += buf_[i];
  mean /= FRAME_LEN;

  float energy = 0, prev = buf_[0] - mean;
  for (int i = 0; i < FRAME_LEN; i++) {
    const float x = buf_[i] - mean;
    energy += x * x;
    re_[i] = (x - PRE_EMPHASIS * prev) * g_window[i];
    im_[i] = 0;
    prev = x;
  }
  for (int i = FRAME_LEN; i < FFT_N; i++) re_[i] = im_[i] = 0;
  *energyDb = 10.0f * log10f(energy / FRAME_LEN + 1.0f);

  fft(re_, im_);
  for (int k = 0; k <= FFT_N / 2; k++) re_[k] = re_[k] * re_[k] + im_[k] * im_[k];

  float logMel[N_MELS];
  for (int m = 0; m < N_MELS; m++) {
    const float lo = g_melLo[m], mid = g_melMid[m], hi = g_melHi[m];
    float sum = 0;
    for (int k = (int)ceilf(lo); k <= (int)hi && k <= FFT_N / 2; k++) {
      const float w = k < mid ? (k - lo) / (mid - lo) : (hi - k) / (hi - mid);
      if (w > 0) sum += w * re_[k];
    }
    // Per-band noise level: bands with only noise in them become a steady value
    float &nm = noiseMel_[m];
    if (nm < 0) nm = sum;
    else if (sum < nm) nm += 0.3f * (sum - nm);
    else nm += 0.003f * (sum - nm);
    logMel[m] = logf(sum + WW_NF_K * nm + 1.0f);
  }
  for (int c = 0; c < N_CEPS; c++) {
    float s = 0;
    for (int m = 0; m < N_MELS; m++) s += g_dct[c][m] * logMel[m];
    ceps[c] = s;
  }
#if WW_DELTA
  for (int c = 0; c < N_CEPS; c++) ceps[N_CEPS + c] = WW_DELTA_W * (ceps[c] - past_[1][c]);
  memcpy(past_[1], past_[0], sizeof past_[0]);
  memcpy(past_[0], ceps, sizeof past_[0]);
#endif
}

// -------------------------------------------------------------- NoiseFloor

void NoiseFloor::update(float e) {
  if (floor_ < 0) floor_ = e;
  else if (e < floor_) floor_ += 0.3f * (e - floor_);      // follows quiet moments fast
  else floor_ += 0.003f * (e - floor_);                    // rises slowly (~7 s)
}

// ----------------------------------------------------------------- Capture

void Capture::start() {
  tpl_.n = 0;
  preCount_ = speechRun_ = silence_ = 0;
  recording_ = false;
}

Capture::Result Capture::feed(const float *ceps, bool start, bool still) {
  if (!recording_) {
    if (preCount_ == PRE) {
      memmove(pre_[0], pre_[1], (PRE - 1) * sizeof pre_[0]);
      preCount_--;
    }
    memcpy(pre_[preCount_++], ceps, sizeof pre_[0]);
    speechRun_ = start ? speechRun_ + 1 : 0;
    if (speechRun_ >= 2) {                                   // 40 ms of sound: it started
      recording_ = true;
      memcpy(tpl_.f, pre_, preCount_ * sizeof pre_[0]);
      tpl_.n = (int16_t)preCount_;
      silence_ = 0;
    }
    return BUSY;
  }
  if (tpl_.n >= MAX_TEMPLATE_FRAMES) return TOO_LONG;
  memcpy(tpl_.f[tpl_.n++], ceps, sizeof tpl_.f[0]);
  silence_ = still ? 0 : silence_ + 1;
  if (silence_ < END_SILENCE) return BUSY;
  tpl_.n -= END_SILENCE - WW_TAIL;                                 // keep 40 ms of the silence after
  return tpl_.n >= MIN_TEMPLATE_FRAMES ? DONE : TOO_SHORT;
}

// ---------------------------------------------------------------- Detector

Detector::Detector() { reset(); }

void Detector::reset() {
  initTables();
  head_ = count_ = tick_ = cooldown_ = 0;
  sinceSpeech_ = 1000;
  pending_ = false;
  lastScore_ = minScore_ = 1e9f;
}

void Detector::setTemplates(const Template *t, int n) {
  nTemplates_ = n < 0 ? 0 : (n > MAX_TEMPLATES ? MAX_TEMPLATES : n);
  for (int i = 0; i < nTemplates_; i++) tpl_[i] = t[i];
  recalc();
}

void Detector::setSensitivity(float s) {
  sensitivity_ = s < 0.5f ? 0.5f : (s > 3.0f ? 3.0f : s);
  recalc();
}

void Detector::recalc() {
  if (nTemplates_ < 2) {
    spread_ = DEFAULT_SPREAD;
  } else {
    // How far each take is from its closest other take = what "the same word, same
    // person" looks like. Nearest only, so takes from two people don't loosen it.
    float sum = 0;
    int ml;
    for (int a = 0; a < nTemplates_; a++) {
      float nearest = 1e9f;
      for (int b = 0; b < nTemplates_; b++)
        if (a != b) {
          const float s = match(tpl_[a], tpl_[b].f, tpl_[b].n, &ml);
          if (s < nearest) nearest = s;
        }
      sum += nearest;
    }
    spread_ = sum / nTemplates_;
  }
  threshold_ = spread_ * sensitivity_;
}

float Detector::minScore() {
  const float m = minScore_;
  minScore_ = 1e9f;
  return m;
}

float Detector::match(const Template &t, const float (*seq)[N_FEAT], int len, int *matchLen) {
  // Subsequence DTW with a bounded slope (Sakoe-Chiba "symmetric P=1"): each step moves
  // 1:1, 1:2 or 2:1, so the word can be said up to 2x faster or slower, but the template
  // can't be squeezed onto a few frames. Score = cost / (template frames + matched frames).
  constexpr float INF = 1e30f;
  static float dA[HISTORY], dB[HISTORY], dC[HISTORY];       // cost rows i-2, i-1, i
  static float eA[HISTORY], eB[HISTORY];                    // distances rows i-1, i
  static int16_t sA[HISTORY], sB[HISTORY], sC[HISTORY];     // where each path started
  const int T = t.n;
  if (T <= 0 || len <= 0) { *matchLen = 0; return 1e9f; }
  if (len > HISTORY) { seq += len - HISTORY; len = HISTORY; }

  float *d2 = dA, *d1 = dB, *d0 = dC, *e1 = eA, *e0 = eB;
  int16_t *s2 = sA, *s1 = sB, *s0 = sC;
  for (int j = 0; j < len; j++) {                            // row 0: may start anywhere
    e0[j] = dist(t.f[0], seq[j]);
    d0[j] = 2 * e0[j];
    s0[j] = (int16_t)j;
    d2[j] = INF;
  }
  for (int i = 1; i < T; i++) {
    { float *t1 = d2; d2 = d1; d1 = d0; d0 = t1; }
    { int16_t *t1 = s2; s2 = s1; s1 = s0; s0 = t1; }
    { float *t1 = e1; e1 = e0; e0 = t1; }
    for (int j = 0; j < len; j++) e0[j] = dist(t.f[i], seq[j]);
    for (int j = 0; j < len; j++) {
      float best = INF;
      int16_t s = 0;
      if (j >= 1 && d1[j - 1] < INF) {                       // 1:1
        best = d1[j - 1] + 2 * e0[j];
        s = s1[j - 1];
      }
      if (j >= 2 && d1[j - 2] < INF) {                       // word slower: 2 frames per template frame
        const float c = d1[j - 2] + 2 * e0[j - 1] + e0[j];
        if (c < best) { best = c; s = s1[j - 2]; }
      }
      if (i >= 2 && j >= 1 && d2[j - 1] < INF) {             // word faster: 2 template frames per frame
        const float c = d2[j - 1] + 2 * e1[j] + e0[j];
        if (c < best) { best = c; s = s2[j - 1]; }
      }
      d0[j] = best;
      s0[j] = s;
    }
  }
  if (d0[len - 1] >= INF) { *matchLen = 0; return 1e9f; }
  const int matched = len - s0[len - 1];
  *matchLen = matched;
  return d0[len - 1] / (float)(T + matched);
}

bool Detector::feed(const float *ceps, bool speech) {
  memcpy(hist_[head_], ceps, sizeof hist_[0]);
  memcpy(hist_[head_ + HISTORY], ceps, sizeof hist_[0]);
  speech_[head_] = speech_[head_ + HISTORY] = speech;
  head_ = (head_ + 1) % HISTORY;
  if (count_ < HISTORY) count_++;
  sinceSpeech_ = speech ? 0 : sinceSpeech_ + 1;

  if (cooldown_ > 0) { cooldown_--; return false; }
  if (nTemplates_ == 0) return false;

  // The word must have just ended: nothing to check after 200 ms of silence.
  if (sinceSpeech_ > 10) {
    lastScore_ = 1e9f;
    if (pending_) { pending_ = false; cooldown_ = 50; return true; }
    return false;
  }
#ifndef WW_EVERY
#define WW_EVERY 1
#endif
  if ((++tick_ % WW_EVERY) && !pending_) return false;          // check every 40 ms

  const float (*all)[N_FEAT] = &hist_[head_ + HISTORY - count_];   // oldest first
  const bool *allSpeech = &speech_[head_ + HISTORY - count_];
  float best = 1e9f;
  for (int i = 0; i < nTemplates_; i++) {
    const int T = tpl_[i].n;
    int w = T + T / 2 + 4;                                   // allow up to ~1.5x slower
    if (w > count_) w = count_;
    int ml;
    const float s = match(tpl_[i], all + (count_ - w), w, &ml);
    if (ml * 10 < T * 6) continue;                           // matched part far too short
    int voiced = 0;
    for (int j = count_ - ml; j < count_; j++) voiced += allSpeech[j];
    if (voiced * 10 < ml * 4) continue;                      // mostly silence: not a word
    if (s < best) best = s;
  }
  lastScore_ = best;
  if (best < minScore_) minScore_ = best;

  if (pending_) {
    // Wait for the score to stop improving: fire at the end of the word.
    if (best < pendingScore_) { pendingScore_ = best; return false; }
    pending_ = false;
    cooldown_ = 50;                                          // 1 s before it can fire again
    return true;
  }
  if (best < threshold_) {
    pending_ = true;
    pendingScore_ = best;
  }
  return false;
}

}  // namespace ww

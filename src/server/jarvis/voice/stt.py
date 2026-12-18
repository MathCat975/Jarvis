"""Speech to text with faster-whisper (runs on this PC: NVIDIA GPU if there is one, else CPU).

Adapted from audio/transcribe.py of the school folder, tested on the KY-038
recordings (2026-12-18):
  * Whisper gets the RAW audio (only DC removed and the level evened out):
    noise gates and boosts made it worse ("petit poignet" instead of "petit poney");
  * Whisper invents text on noise ("Sous-titrage ST' 501", "Merci d'avoir regardé
    cette vidéo"), so results that look invented are rejected (ok = False).
"""

from __future__ import annotations

import glob
import logging
import os
import re
import sys
import threading
import time
from dataclasses import dataclass

import numpy as np

log = logging.getLogger(__name__)

SAMPLE_RATE = 16000

# Whisper "hears" these on noise or unclear audio (subtitle credits, YouTube outros)
HALLUCINATIONS = (
    "sous-titr", "merci d'avoir regard", "thanks for watching", "thank you for watching",
    "right back", "субтитр", "terima kasih", "amara.org", "see you in the next",
)

# "Jarvis, quelle heure est-il" -> command "quelle heure est-il"
_WAKE_PREFIX = re.compile(r"^\s*(?:(?:hey|ok|dis|eh)\s+)?jarvis\b[\s,.!?:;-]*", re.IGNORECASE)


@dataclass
class SttResult:
    text: str          # what Whisper heard ("" when rejected)
    command: str       # the text without a leading "Jarvis"
    ok: bool
    reason: str        # why it was rejected, "" when ok
    language: str
    seconds: float     # time spent transcribing
    raw_text: str      # what Whisper said, even when rejected (for the log)


def _add_cuda_dlls() -> None:
    # The nvidia-* pip wheels (cuBLAS, cuDNN) put their DLLs in site-packages, not on PATH.
    for base in sys.path:
        for d in glob.glob(os.path.join(base, "nvidia", "*", "bin")):
            try:
                os.add_dll_directory(d)
            except (OSError, AttributeError):
                continue
            os.environ["PATH"] = d + os.pathsep + os.environ.get("PATH", "")


def normalise(pcm: np.ndarray) -> np.ndarray:
    """int16 samples from the ESP32 -> float32 for Whisper, DC removed."""
    x = pcm.astype(np.float32)
    if x.size:
        x -= x.mean()
    peak = float(np.abs(x).max()) if x.size else 0.0
    # Same level as the recordings that transcribed well (peak ~0.6 of full scale).
    # The gain is capped so a silent take isn't turned into loud hiss.
    gain = min(0.6 / peak, 200.0 / 32768) if peak > 0 else 0.0
    return x * gain


def _rejection(segments, text: str, info, forced_language: str | None) -> str:
    if not text:
        return "nothing recognised"
    low = text.lower()
    if any(h in low for h in HALLUCINATIONS):
        return "known Whisper hallucination phrase"
    if max(s.no_speech_prob for s in segments) > 0.5:
        return "Whisper thinks there is no speech"
    if not forced_language and info.language_probability < 0.9:
        return f"unsure which language this is (p={info.language_probability:.2f})"
    if min(s.avg_logprob for s in segments) < -0.6:
        return "Whisper is guessing (low confidence)"
    if max(s.compression_ratio for s in segments) > 2.4:
        return "repetition loop"
    return ""


class SpeechToText:
    """Loads the Whisper model once and reuses it. Thread-safe (one job at a time)."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._model = None
        self._model_name: str | None = None
        self.device = "not loaded"

    def _load(self, name: str) -> None:
        if self._model is not None and self._model_name == name:
            return
        _add_cuda_dlls()
        from faster_whisper import WhisperModel  # slow import: only when needed

        t0 = time.perf_counter()
        self._model = None
        self.device = "loading"
        try:
            self._model = WhisperModel(name, device="cuda", compute_type="int8_float16")
            self.device = "GPU"
        except Exception as exc:  # no NVIDIA GPU, or the CUDA libraries are missing
            log.info("Whisper on GPU unavailable (%s), using the CPU", exc.__class__.__name__)
            self._model = WhisperModel(name, device="cpu", compute_type="int8")
            self.device = "CPU"
        self._model_name = name
        log.info("Whisper %s loaded on %s in %.1f s", name, self.device, time.perf_counter() - t0)

    @property
    def model_name(self) -> str | None:
        return self._model_name

    def warm_up(self, model_name: str) -> None:
        """Load the model ahead of the first command (the first run also downloads it)."""
        with self._lock:
            self._load(model_name)

    def transcribe(self, pcm: np.ndarray, model_name: str, language: str | None) -> SttResult:
        audio = normalise(pcm)
        with self._lock:
            self._load(model_name)
            t0 = time.perf_counter()
            segments, info = self._model.transcribe(
                audio, language=language, beam_size=5, vad_filter=False,
                condition_on_previous_text=False,
            )
            segments = list(segments)
            seconds = time.perf_counter() - t0
        raw = " ".join(s.text.strip() for s in segments).strip()
        why = _rejection(segments, raw, info, language) if segments else "nothing recognised"
        text = "" if why else raw
        command = _WAKE_PREFIX.sub("", text).strip()
        if command:
            command = command[0].upper() + command[1:]
        return SttResult(text=text, command=command, ok=not why, reason=why,
                         language=info.language, seconds=seconds, raw_text=raw)

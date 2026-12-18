"""The brain: turns what you said into Jarvis's answer.

Two backends, picked in card 02 of the settings page (settings.brain.provider):
  * "claude":     Claude through the Anthropic SDK (model and effort from settings.claude);
  * "compatible": any OpenAI-compatible site (POST <base_url>/chat/completions),
                  e.g. DeepSeek through codeify.cc.

Each device (ESP32) has a short memory, so follow-ups like "and tomorrow?" work.
The memory only ever grows: when it's full or idle for a while it starts over,
instead of dropping the oldest turns (Claude checks that past turns it sees are
unchanged, and its thinking blocks are replayed untouched).
"""

from __future__ import annotations

import json
import logging
import re
import threading
import time
import urllib.error
import urllib.request
from dataclasses import dataclass, field

import anthropic

from ..config import SecretStore, Settings, SettingsStore

log = logging.getLogger(__name__)

MEMORY_TURNS = 8            # questions remembered before starting over
MEMORY_IDLE_S = 5 * 60      # forget the conversation after 5 minutes of silence
MAX_TOKENS = 1024           # answers are one or two sentences; this leaves room for thinking
TIMEOUT_S = 60

# Claude models that support the server-side refusal fallback
_FALLBACK_MODELS = {"claude-opus-5-5", "claude-sonnet-5-5"}

LANGUAGE_NAMES = {"fr": "French", "en": "English"}


@dataclass
class Answer:
    ok: bool
    text: str           # what Jarvis says ("" when not ok)
    error: str          # why it failed, "" when ok
    seconds: float
    backend: str        # "claude:<model>" or "compatible:<model>"


@dataclass
class _Memory:
    backend: str = ""
    messages: list = field(default_factory=list)   # in the backend's own format
    turns: int = 0
    last: float = 0.0


def system_prompt(settings: Settings) -> str:
    a = settings.assistant
    return (
        f"{a.personality.strip()}\n\n"
        f"Your name is {a.name}. Always answer in {LANGUAGE_NAMES.get(a.language, a.language)}. "
        "What the user says comes from speech recognition, so it may have small mistakes: "
        "guess what they meant. Your answer scrolls on a small LED matrix and is read aloud: "
        "plain text only, no Markdown, no lists, no emoji, ideally under 200 characters."
    )


class Brain:
    """Thread-safe: one question at a time per device."""

    def __init__(self, settings_store: SettingsStore, secret_store: SecretStore) -> None:
        self._settings = settings_store
        self._secrets = secret_store
        self._lock = threading.Lock()
        self._memory: dict[str, _Memory] = {}

    def forget(self, device: str | None = None) -> None:
        with self._lock:
            if device is None:
                self._memory.clear()
            else:
                self._memory.pop(device, None)

    def ask(self, device: str, text: str) -> Answer:
        settings = self._settings.load()
        b = settings.brain
        backend = f"claude:{settings.claude.model}" if b.provider == "claude" else f"compatible:{b.model}"
        t0 = time.perf_counter()
        with self._lock:
            mem = self._memory.setdefault(device, _Memory())
            now = time.time()
            if (mem.backend != backend or mem.turns >= MEMORY_TURNS
                    or now - mem.last > MEMORY_IDLE_S):
                mem.backend, mem.messages, mem.turns = backend, [], 0
            try:
                if b.provider == "claude":
                    reply = self._ask_claude(settings, mem, text)
                else:
                    reply = self._ask_compatible(settings, mem, text)
            except _BrainError as exc:
                return Answer(False, "", str(exc), time.perf_counter() - t0, backend)
            except Exception as exc:  # never let one question kill the voice worker
                log.exception("Brain failed")
                return Answer(False, "", f"unexpected error ({exc.__class__.__name__})",
                              time.perf_counter() - t0, backend)
            mem.turns += 1
            mem.last = time.time()
        return Answer(True, reply, "", time.perf_counter() - t0, backend)

    # ---------------------------------------------------------------- Claude
    def _ask_claude(self, settings: Settings, mem: _Memory, text: str) -> str:
        key = self._secrets.get("anthropic")
        try:
            client = anthropic.Anthropic(api_key=key) if key else anthropic.Anthropic()
        except anthropic.AnthropicError as exc:
            raise _BrainError(f"no Claude credentials: save an Anthropic key ({exc})") from exc
        client = client.with_options(timeout=TIMEOUT_S, max_retries=1)
        model = settings.claude.model
        messages = mem.messages + [{"role": "user", "content": text}]
        kwargs = dict(
            model=model,
            max_tokens=MAX_TOKENS,
            system=system_prompt(settings),
            messages=messages,
            # Thinking is left out: these models then think adaptively (as needed).
            output_config={"effort": settings.claude.effort},
        )
        try:
            if model in _FALLBACK_MODELS:
                # If a safety check declines, the API retries on a fallback model.
                response = client.beta.messages.create(
                    betas=["server-side-fallback-2026-07-01"], fallbacks="default", **kwargs)
            else:
                response = client.messages.create(**kwargs)
        except anthropic.AuthenticationError as exc:
            raise _BrainError("Claude rejected the API key (401)") from exc
        except anthropic.RateLimitError as exc:
            raise _BrainError("Claude: too many requests or no credit left (429)") from exc
        except anthropic.BadRequestError as exc:
            mem.messages, mem.turns = [], 0      # start the conversation over next time
            raise _BrainError(f"Claude refused the request (400): {exc.message[:200]}") from exc
        except anthropic.APIStatusError as exc:
            raise _BrainError(f"Claude API error {exc.status_code}") from exc
        except anthropic.APIConnectionError as exc:
            raise _BrainError("can't reach Claude: check the internet connection") from exc

        if response.stop_reason == "refusal":
            raise _BrainError("Claude declined to answer that")
        reply = " ".join(b.text for b in response.content if b.type == "text").strip()
        if not reply:
            raise _BrainError(f"Claude gave no text (stop reason: {response.stop_reason})")
        # Keep the reply exactly as returned (thinking blocks included) for the next turn.
        mem.messages = messages + [{
            "role": "assistant",
            "content": [b.model_dump(mode="json", by_alias=True, exclude_none=True) for b in response.content],
        }]
        return reply

    # ---------------------------------------------------------------- OpenAI-compatible
    def _ask_compatible(self, settings: Settings, mem: _Memory, text: str) -> str:
        b = settings.brain
        if not b.base_url:
            raise _BrainError("no API address set in card 02")
        key = self._secrets.resolve("compatible")
        if not key:
            raise _BrainError("no key saved for the OpenAI-compatible site (card 01)")
        history = mem.messages + [{"role": "user", "content": text}]
        body = {
            "model": b.model,
            "messages": [{"role": "system", "content": system_prompt(settings)}] + history,
            "max_tokens": MAX_TOKENS,
            "stream": False,
        }
        req = urllib.request.Request(
            b.base_url.rstrip("/") + "/chat/completions", data=json.dumps(body).encode(), method="POST",
            headers={"Authorization": f"Bearer {key}", "Content-Type": "application/json",
                     "User-Agent": "jarvis"})
        try:
            with urllib.request.urlopen(req, timeout=TIMEOUT_S) as res:
                data = json.loads(res.read().decode("utf-8", "replace"))
        except urllib.error.HTTPError as exc:
            detail = exc.read(1000).decode("utf-8", "replace")
            try:
                err = json.loads(detail).get("error", detail)
                detail = err.get("message", str(err)) if isinstance(err, dict) else str(err)
            except (ValueError, AttributeError):
                pass
            raise _BrainError(f"the site answered {exc.code}: {detail[:200]}") from exc
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            raise _BrainError(f"can't reach {b.base_url} ({exc.__class__.__name__})") from exc
        except ValueError as exc:
            raise _BrainError("the site's answer wasn't JSON") from exc

        try:
            reply = data["choices"][0]["message"].get("content") or ""
        except (KeyError, IndexError, TypeError, AttributeError) as exc:
            raise _BrainError(f"unexpected answer from the site: {str(data)[:200]}") from exc
        # Some reasoning models put their thoughts in <think>...</think> before the answer.
        reply = re.sub(r"<think>.*?</think>", "", reply, flags=re.DOTALL).strip()
        if not reply:
            raise _BrainError("the model gave an empty answer")
        mem.messages = history + [{"role": "assistant", "content": reply}]
        return reply


class _BrainError(Exception):
    """A failure with a message fit for the settings page."""

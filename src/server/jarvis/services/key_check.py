"""Check that a saved API key works, for every provider in config/providers.py.

Each test is a free, read-only request (list models, read the account...):
nothing is generated and nothing is billed. Claude goes through the Anthropic
SDK; the others are one plain HTTPS GET (standard library, no extra package).
"""

from __future__ import annotations

import json
import urllib.error
import urllib.request

from ..config.providers import PROVIDERS
from ..config.schema import Settings
from .claude_check import check_claude

TIMEOUT_S = 10

# provider -> (url, header name, header value format, what a success means)
_HTTP_CHECKS = {
    "openai": ("https://api.openai.com/v1/models", "Authorization", "Bearer {}", "OpenAI"),
    "gemini": ("https://generativelanguage.googleapis.com/v1beta/models", "x-goog-api-key", "{}", "Gemini"),
    "groq": ("https://api.groq.com/openai/v1/models", "Authorization", "Bearer {}", "Groq"),
    "elevenlabs": ("https://api.elevenlabs.io/v1/user", "xi-api-key", "{}", "ElevenLabs"),
    # OpenWeather only takes the key in the URL. Any place works for a test.
    "openweather": ("https://api.openweathermap.org/data/2.5/weather?lat=48.85&lon=2.35&appid={key}",
                    None, None, "OpenWeather"),
}


def check_key(provider: str, key: str | None, settings: Settings) -> dict:
    """Return {"ok": bool, "message": str}."""
    if provider == "anthropic":
        # With no key, the SDK also finds ANTHROPIC_API_KEY or an `ant auth login` sign-in.
        return check_claude(key, settings.claude.model)
    if not key:
        return {"ok": False, "message": f"No key saved (and no {PROVIDERS[provider].env} on this PC)."}
    if provider == "compatible":
        return _check_compatible(key, settings.brain.base_url, settings.brain.model)

    url, header, value, name = _HTTP_CHECKS[provider]
    req = urllib.request.Request(url.format(key=key), headers={"User-Agent": "jarvis-settings"})
    if header:
        req.add_header(header, value.format(key))
    try:
        with urllib.request.urlopen(req, timeout=TIMEOUT_S):
            return {"ok": True, "message": f"Connected: {name} accepted the key."}
    except urllib.error.HTTPError as exc:
        body = exc.read(2000).decode("utf-8", "replace")
        if _limited_but_valid(provider, exc.code, body):
            return {"ok": True, "message": f"Connected: {name} accepted the key (it has limited permissions)."}
        return {"ok": False, "message": _explain(provider, name, exc.code, body)}
    except (urllib.error.URLError, TimeoutError, OSError):
        return {"ok": False, "message": f"Can't reach {name}. Check the internet connection."}


def _check_compatible(key: str, base_url: str, model: str) -> dict:
    """OpenAI-compatible site: GET <base_url>/models, then look for the chosen model."""
    if not base_url:
        return {"ok": False, "message": "Set the site's API address in card 02 first (e.g. https://…/v1), then save."}
    url = base_url.rstrip("/") + "/models"
    req = urllib.request.Request(url, headers={"User-Agent": "jarvis-settings", "Authorization": f"Bearer {key}"})
    try:
        with urllib.request.urlopen(req, timeout=TIMEOUT_S) as res:
            body = res.read(2_000_000).decode("utf-8", "replace")
    except urllib.error.HTTPError as exc:
        body = exc.read(2000).decode("utf-8", "replace")
        if exc.code in (401, 403) and ("Just a moment" in body or "cf-chl" in body):
            return {"ok": False, "message": f"{url} answered with a bot check page, not the API. "
                                            "The API address is probably different (look for /v1 or api. in the site's docs)."}
        if exc.code == 404:
            return {"ok": False, "message": f"Nothing at {url} (404). Check the API address: it usually ends in /v1."}
        return {"ok": False, "message": _explain("compatible", "The site", exc.code, body)}
    except (urllib.error.URLError, TimeoutError, OSError, ValueError) as exc:
        return {"ok": False, "message": f"Can't reach {url} ({exc.__class__.__name__}). Check the address."}

    try:
        ids = [m.get("id") for m in json.loads(body).get("data", []) if isinstance(m, dict)]
    except (ValueError, AttributeError):
        return {"ok": False, "message": f"{url} didn't answer like an OpenAI-compatible API. Check the address."}
    if not ids:
        # Some sites (codeify.cc) answer /models with {} without even checking the key.
        return _probe_chat(key, base_url, model)
    if model in ids:
        return {"ok": True, "message": f"Connected: the key works and {model} is available."}
    similar = [i for i in ids if i and model.split("-")[0].lower() in i.lower()][:5]
    return {"ok": False, "message": f"The key works, but {model} isn't in the site's {len(ids)} models."
            + (f" Close names: {', '.join(similar)}." if similar else "")}


def _probe_chat(key: str, base_url: str, model: str) -> dict:
    """POST an EMPTY chat request: the site checks the key, then refuses the request
    (no messages), so nothing is generated or billed."""
    url = base_url.rstrip("/") + "/chat/completions"
    data = json.dumps({"model": model, "messages": []}).encode()
    req = urllib.request.Request(url, data=data, method="POST", headers={
        "User-Agent": "jarvis-settings", "Authorization": f"Bearer {key}", "Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=TIMEOUT_S):
            return {"ok": True, "message": f"Connected: the key works with {model}."}
    except urllib.error.HTTPError as exc:
        body = exc.read(2000).decode("utf-8", "replace")
        low = body.lower()
        if exc.code in (401, 403):
            return {"ok": False, "message": f"The site rejected the key ({exc.code}). Check it and save it again."}
        if "model" in low and any(w in low for w in ("not found", "not exist", "unknown", "invalid model", "unsupported")):
            return {"ok": False, "message": f"The key works, but the site doesn't know the model {model}. Check its exact name."}
        if exc.code in (400, 422):
            return {"ok": True, "message": f"Connected: the key works (the site doesn't list its models, "
                                           f"so {model} will be confirmed on the first real question)."}
        if exc.code == 404:
            return {"ok": False, "message": f"Nothing at {url} (404). Check the API address: it usually ends in /v1."}
        return {"ok": False, "message": _explain("compatible", "The site", exc.code, body)}
    except (urllib.error.URLError, TimeoutError, OSError) as exc:
        return {"ok": False, "message": f"Can't reach {url} ({exc.__class__.__name__}). Check the address."}


def _limited_but_valid(provider: str, code: int, body: str) -> bool:
    # An ElevenLabs key restricted to e.g. text-to-speech can't read the account,
    # but the key itself is real.
    return provider == "elevenlabs" and code == 401 and "missing_permissions" in body


def _explain(provider: str, name: str, code: int, body: str) -> str:
    if code in (401, 403) or (provider == "gemini" and code == 400 and "API_KEY_INVALID" in body):
        msg = f"{name} rejected the key ({code}). Check it and save it again."
        if provider == "openweather":
            msg += " New OpenWeather keys can take up to 2 hours to start working."
        return msg
    if code == 429:
        return f"{name} says too many requests or no credit left (429)."
    try:
        detail = json.loads(body).get("error", {})
        detail = detail.get("message") if isinstance(detail, dict) else str(detail)
    except (ValueError, AttributeError):
        detail = None
    return f"{name} error {code}" + (f": {detail[:200]}" if detail else ".")

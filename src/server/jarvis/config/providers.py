"""The services Jarvis can hold an API key for.

Adding one: add a Provider here, and a test for it in services/key_check.py.
"""

from __future__ import annotations

from dataclasses import asdict, dataclass


@dataclass(frozen=True)
class Provider:
    id: str            # used in the URL (/api/secrets/<id>) and in data/secrets.json
    label: str
    used_for: str      # shown on the page
    console: str       # where to create a key
    env: str           # environment variable used when no key is saved here
    prefix: str = ""   # keys start with this ("" = no check)
    placeholder: str = ""


PROVIDERS: dict[str, Provider] = {p.id: p for p in (
    Provider("anthropic", "Anthropic (Claude)", "The brain: answers what you say.",
             "platform.claude.com", "ANTHROPIC_API_KEY", "sk-ant-", "sk-ant-…"),
    Provider("compatible", "OpenAI-compatible site", "Other models (e.g. DeepSeek): set its address and model in card 02.",
             "the site's dashboard (e.g. codeify.cc)", "COMPATIBLE_API_KEY", "", "cf-…"),
    Provider("openai", "OpenAI", "Optional: other models, Whisper or voices in the cloud.",
             "platform.openai.com/api-keys", "OPENAI_API_KEY", "sk-", "sk-…"),
    Provider("gemini", "Google Gemini", "Optional: other models.",
             "aistudio.google.com/apikey", "GEMINI_API_KEY", "AIza", "AIza…"),
    Provider("groq", "Groq", "Optional: very fast speech-to-text in the cloud (Whisper).",
             "console.groq.com/keys", "GROQ_API_KEY", "gsk_", "gsk_…"),
    Provider("elevenlabs", "ElevenLabs", "Optional: natural voices for text-to-speech.",
             "elevenlabs.io/app/settings/api-keys", "ELEVENLABS_API_KEY", "", "sk_…"),
    Provider("openweather", "OpenWeather", "Optional: weather for \"what's the weather like?\".",
             "home.openweathermap.org/api_keys", "OPENWEATHER_API_KEY", "", "32 characters"),
)}


def provider_options() -> list[dict]:
    return [asdict(p) for p in PROVIDERS.values()]

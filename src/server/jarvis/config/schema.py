"""Settings schema: every option the config page can edit, with its default.

Secrets (the API key) are NOT part of this model: they live in SecretStore so
they are never sent back to the browser.
"""

from typing import Literal

from pydantic import BaseModel, Field

ClaudeModel = Literal["claude-opus-5-5", "claude-sonnet-5-5", "claude-haiku-5-5"]
Effort = Literal["low", "medium", "high"]
Language = Literal["fr", "en"]
WhisperModel = Literal["tiny", "base", "small", "medium"]
BaudRate = Literal[115200, 921600]

DEFAULT_PERSONALITY = (
    "Tu es JARVIS, l'assistant IA d'un majordome britannique : poli, efficace, "
    "avec un humour pince-sans-rire. Tes réponses sont lues à voix haute : "
    "réponds en une ou deux phrases courtes, sans listes ni mise en forme."
)


class AssistantSettings(BaseModel):
    name: str = Field("Jarvis", min_length=1, max_length=32)
    language: Language = "fr"
    personality: str = Field(DEFAULT_PERSONALITY, min_length=1, max_length=4000)


class ClaudeSettings(BaseModel):
    model: ClaudeModel = "claude-opus-5-5"
    # Low effort keeps spoken answers fast; raise it for harder questions.
    effort: Effort = "low"


class SpeechSettings(BaseModel):
    wake_word_enabled: bool = True
    wake_word: Literal["hey_jarvis"] = "hey_jarvis"
    stt_model: WhisperModel = "small"
    tts_voice: str = Field("fr_FR-siwis-medium", min_length=1, max_length=100)


class DeviceSettings(BaseModel):
    serial_port: str = Field("COM5", min_length=1, max_length=64)
    baud_rate: BaudRate = 921600
    matrix_brightness: int = Field(2, ge=0, le=15)


class Settings(BaseModel):
    assistant: AssistantSettings = Field(default_factory=AssistantSettings)
    claude: ClaudeSettings = Field(default_factory=ClaudeSettings)
    speech: SpeechSettings = Field(default_factory=SpeechSettings)
    device: DeviceSettings = Field(default_factory=DeviceSettings)

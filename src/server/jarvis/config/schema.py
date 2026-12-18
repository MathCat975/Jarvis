"""Settings schema: every option the config page can edit, with its default.

Secrets (the API key) are NOT part of this model: they live in SecretStore so
they are never sent back to the browser.
"""

from typing import Literal

from pydantic import BaseModel, Field

ClaudeModel = Literal["claude-opus-5-5", "claude-sonnet-5-5", "claude-haiku-5-5"]
Effort = Literal["low", "medium", "high"]
Language = Literal["fr", "en"]
WhisperModel = Literal["tiny", "base", "small", "medium", "large-v3-turbo", "large-v3"]
BaudRate = Literal[115200, 921600]
BrainProvider = Literal["claude", "compatible"]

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


class BrainSettings(BaseModel):
    # Which service answers: Claude, or any site with an OpenAI-compatible API
    # (DeepSeek through a gateway such as codeify.cc, OpenRouter, a local server...).
    provider: BrainProvider = "claude"
    base_url: str = Field("https://codeify.cc/v1", max_length=300, pattern=r"^(https?://\S+)?$")
    model: str = Field("deepseek-v4.1-flash-1214", min_length=1, max_length=200)


class SpeechSettings(BaseModel):
    # Waking up (two quick claps) is detected on the ESP32; only speech-to-text runs here.
    stt_model: WhisperModel = "small"
    tts_voice: str = Field("fr_FR-siwis-medium", min_length=1, max_length=100)


class DeviceSettings(BaseModel):
    serial_port: str = Field("COM5", min_length=1, max_length=64)
    baud_rate: BaudRate = 921600
    matrix_brightness: int = Field(2, ge=0, le=15)


class MqttSettings(BaseModel):
    # True: the server runs its own broker (nothing to install). False: connect to
    # another broker (e.g. Mosquitto) at host:port. Changes apply after a restart.
    embedded_broker: bool = True
    host: str = Field("127.0.0.1", min_length=1, max_length=253)
    port: int = Field(1883, ge=1, le=65535)


class Settings(BaseModel):
    assistant: AssistantSettings = Field(default_factory=AssistantSettings)
    brain: BrainSettings = Field(default_factory=BrainSettings)
    claude: ClaudeSettings = Field(default_factory=ClaudeSettings)
    speech: SpeechSettings = Field(default_factory=SpeechSettings)
    device: DeviceSettings = Field(default_factory=DeviceSettings)
    mqtt: MqttSettings = Field(default_factory=MqttSettings)

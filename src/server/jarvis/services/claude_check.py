"""Check that Claude can be reached with the configured credentials.

Uses the Models API (no tokens, nothing billed).
"""

from __future__ import annotations

import anthropic


def check_claude(api_key: str | None, model: str) -> dict:
    """Return {"ok": bool, "message": str}.

    With no key saved, the SDK falls back to ANTHROPIC_API_KEY or an
    `ant auth login` sign-in on this PC.
    """
    try:
        client = anthropic.Anthropic(api_key=api_key) if api_key else anthropic.Anthropic()
        info = client.with_options(timeout=10.0, max_retries=0).models.retrieve(model)
        return {"ok": True, "message": f"Connected: {info.display_name} is available."}
    except anthropic.AuthenticationError:
        return {"ok": False, "message": "The API key was rejected (401). Check it and save it again."}
    except anthropic.PermissionDeniedError:
        return {"ok": False, "message": "This key isn't allowed to use the API (403)."}
    except anthropic.NotFoundError:
        return {"ok": False, "message": f"Model {model} isn't available for this account (404)."}
    except anthropic.RateLimitError:
        return {"ok": False, "message": "Rate limited (429). Try again in a minute."}
    except anthropic.APIStatusError as exc:
        return {"ok": False, "message": f"API error {exc.status_code}."}
    except anthropic.APIConnectionError:
        return {"ok": False, "message": "Can't reach the Anthropic API. Check the internet connection."}
    except anthropic.AnthropicError as exc:
        # e.g. no key saved and no other credentials on this PC
        return {"ok": False, "message": f"No usable credentials: {exc}"}

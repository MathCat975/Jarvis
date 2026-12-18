// Jarvis settings page: loads /api/state, binds every [data-path] field to
// the settings object, and saves it back with PUT /api/settings.

const $ = (sel) => document.querySelector(sel);
const fields = () => [...document.querySelectorAll("[data-path]")];

let saved = null;     // settings as last loaded/saved from the server
let options = null;   // dropdown choices from the server

const LANGUAGE_LABELS = { fr: "Français", en: "English" };

// ---------- API ----------
async function api(method, path, body) {
  const res = await fetch(path, {
    method,
    headers: { "X-Jarvis": "1", ...(body ? { "Content-Type": "application/json" } : {}) },
    body: body ? JSON.stringify(body) : undefined,
  });
  const data = await res.json().catch(() => ({}));
  if (!res.ok) {
    const d = data.detail;
    const msg = Array.isArray(d) ? d.map((e) => `${e.loc.slice(1).join(".")}: ${e.msg}`).join("; ") : d;
    throw new Error(msg || `Error ${res.status}`);
  }
  return data;
}

// ---------- helpers ----------
const getPath = (obj, path) => path.split(".").reduce((o, k) => o?.[k], obj);
function setPath(obj, path, value) {
  const keys = path.split(".");
  const last = keys.pop();
  keys.reduce((o, k) => o[k], obj)[last] = value;
}

function fillSelect(select, items) {
  select.replaceChildren(
    ...items.map(({ value, label }) => {
      const opt = document.createElement("option");
      opt.value = String(value);
      opt.textContent = label;
      return opt;
    })
  );
}

let toastTimer;
function toast(msg, isError = false) {
  const t = $("#toast");
  t.textContent = msg;
  t.classList.toggle("err", isError);
  t.classList.add("show");
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => t.classList.remove("show"), isError ? 5000 : 2500);
}

// ---------- form <-> settings ----------
function readForm() {
  const s = structuredClone(saved);
  for (const el of fields()) {
    let v = el.type === "checkbox" ? el.checked : el.value;
    if (el.dataset.type === "number") v = Number(v);
    setPath(s, el.dataset.path, v);
  }
  return s;
}

function writeForm(s) {
  for (const el of fields()) {
    const v = getPath(s, el.dataset.path);
    if (el.type === "checkbox") el.checked = Boolean(v);
    else el.value = String(v);
  }
  $("#brightness-out").textContent = s.device.matrix_brightness;
}

function updateBrain() {
  const compatible = $("[data-path='brain.provider']").value === "compatible";
  $("#brain-compatible").hidden = !compatible;
  $("#brain-claude").hidden = compatible;
}

function updateDirty() {
  updateBrain();
  const dirty = JSON.stringify(readForm()) !== JSON.stringify(saved);
  $("#dirty").hidden = !dirty;
  $("#save").disabled = !dirty;
  $("#brightness-out").textContent = $("[data-path='device.matrix_brightness']").value;
}

// ---------- API keys (one row per provider) ----------
const keyRows = new Map();

function buildKeyRow(p) {
  const box = el("div", "key-row");
  const head = el("div", "key-head");
  const status = el("span", "key-status");
  head.append(el("label", "", p.label), status);
  const input = el("input");
  input.type = "password";
  input.placeholder = p.placeholder;
  input.autocomplete = "off";
  input.spellcheck = false;
  input.setAttribute("aria-label", `${p.label} API key`);
  const save = el("button", "", "Save");
  const test = el("button", "ghost", "Test");
  const remove = el("button", "ghost", "Remove");
  const row = el("div", "row");
  row.append(input, save, test, remove);
  const result = el("div", "result");
  box.append(head, el("p", "hint", `${p.used_for} Get a key at ${p.console}.`), row, result);

  const show = (ok, msg) => { result.className = "result " + (ok === null ? "" : ok ? "ok" : "err"); result.textContent = msg; };

  save.addEventListener("click", async () => {
    if (!input.value.trim()) return toast("Paste a key first", true);
    try {
      const state = await api("PUT", `/api/secrets/${p.id}`, { api_key: input.value });
      input.value = "";
      renderKeys(state.secrets);
      show(null, "");
      toast(`${p.label} key saved`);
    } catch (e) {
      toast(e.message, true);
    }
  });
  input.addEventListener("keydown", (e) => { if (e.key === "Enter") save.click(); });

  remove.addEventListener("click", async () => {
    if (!confirm(`Remove the saved ${p.label} key from this PC?`)) return;
    try {
      renderKeys((await api("DELETE", `/api/secrets/${p.id}`)).secrets);
      show(null, "");
      toast(`${p.label} key removed`);
    } catch (e) {
      toast(e.message, true);
    }
  });

  test.addEventListener("click", async () => {
    if ((p.id === "anthropic" || p.id === "compatible") && !$("#save").disabled) {
      return show(false, "Save your changes first (the test uses the saved model and address).");
    }
    show(null, "Testing…");
    try {
      const r = await api("POST", `/api/check/${p.id}`);
      show(r.ok, r.message);
    } catch (e) {
      show(false, e.message);
    }
  });

  $("#keys").append(box);
  return { status, remove, provider: p };
}

function renderKeys(secrets) {
  for (const p of options.providers) {
    let ui = keyRows.get(p.id);
    if (!ui) keyRows.set(p.id, (ui = buildKeyRow(p)));
    const k = secrets[p.id] ?? {};
    let text = "Not set";
    if (k.set) text = `✓ Saved (ends in ${k.hint})`;
    else if (k.env) text = `✓ From ${p.env}`;
    else if (p.id === "anthropic") text = "Not saved · ant login";
    ui.status.className = "key-status " + (k.set || k.env ? "set" : "unset");
    ui.status.textContent = text;
    ui.remove.hidden = !k.set;
  }
}

function applyState(state) {
  saved = state.settings;
  options = state.options;
  renderKeys(state.secrets);
  writeForm(saved);
  updateDirty();
}

// ---------- serial ports ----------
async function loadPorts() {
  const select = $("[data-path='device.serial_port']");
  const current = saved?.device.serial_port;
  let ports = [];
  try {
    ports = await api("GET", "/api/serial-ports");
  } catch (e) {
    toast(`Couldn't list ports: ${e.message}`, true);
  }
  const items = ports.map((p) => ({
    value: p.device,
    label: `${p.device} · ${p.description}${p.likely_esp32 ? " (ESP32?)" : ""}`,
  }));
  if (current && !ports.some((p) => p.device === current)) {
    items.unshift({ value: current, label: `${current} · not connected` });
  }
  fillSelect(select, items);
  select.value = current ?? items[0]?.value ?? "";
  updateDirty();
}

// ---------- init ----------
async function init() {
  const state = await api("GET", "/api/state");
  const o = state.options;
  fillSelect($("[data-path='brain.provider']"), o.brains);
  fillSelect($("[data-path='claude.model']"), o.models);
  fillSelect($("[data-path='claude.effort']"), o.efforts.map((v) => ({ value: v, label: v })));
  fillSelect($("[data-path='assistant.language']"), o.languages.map((v) => ({ value: v, label: LANGUAGE_LABELS[v] ?? v })));
  fillSelect($("[data-path='speech.stt_model']"), o.stt_models.map((v) => ({ value: v, label: v })));
  fillSelect($("[data-path='device.baud_rate']"), o.baud_rates.map((v) => ({ value: v, label: String(v) })));
  saved = state.settings;
  await loadPorts();
  applyState(state);
}

// ---------- events ----------
document.addEventListener("input", (e) => { if (e.target.dataset.path) updateDirty(); });
document.addEventListener("change", (e) => { if (e.target.dataset.path) updateDirty(); });

window.addEventListener("beforeunload", (e) => {
  if (!$("#save").disabled) e.preventDefault();
});

$("#save").addEventListener("click", async () => {
  $("#save").disabled = true;
  try {
    applyState(await api("PUT", "/api/settings", readForm()));
    toast("Settings saved");
  } catch (e) {
    toast(e.message, true);
    updateDirty();
  }
});

$("#refresh-ports").addEventListener("click", loadPorts);

// ---------- brain: "Try it" ----------
async function ask() {
  const input = $("#ask-text");
  const text = input.value.trim();
  if (!text) return;
  if (!$("#save").disabled) return toast("Save your changes first (the brain uses the saved settings)", true);
  const li = el("li");
  li.append(el("span", "", `${text}  `), el("span", "when", "thinking…"));
  $("#ask-log").prepend(li);
  input.value = "";
  $("#ask-send").disabled = true;
  try {
    const r = await api("POST", "/api/brain/ask", { text, show: $("#ask-show").checked });
    li.lastChild.remove();
    li.append(r.ok ? el("div", "answer", r.text) : el("div", "answer err", r.error),
              el("span", "when", `${r.seconds} s · ${r.backend}`));
  } catch (e) {
    li.lastChild.remove();
    li.append(el("div", "answer err", e.message));
  } finally {
    $("#ask-send").disabled = false;
    input.focus();
  }
}
$("#ask-send").addEventListener("click", ask);
$("#ask-text").addEventListener("keydown", (e) => { if (e.key === "Enter") ask(); });
$("#ask-forget").addEventListener("click", async () => {
  try {
    await api("POST", "/api/brain/forget");
    $("#ask-log").replaceChildren();
    toast("New conversation");
  } catch (e) {
    toast(e.message, true);
  }
});

// ---------- voice (MQTT) ----------
const deviceEls = new Map();

function el(tag, cls, text) {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (text !== undefined) e.textContent = text;
  return e;
}

function timeOf(t) {
  return new Date(t * 1000).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit" });
}

async function sendVoiceCmd(device, body, done) {
  try {
    await api("POST", `/api/voice/${encodeURIComponent(device)}/cmd`, body);
    if (done) toast(done);
  } catch (e) {
    toast(e.message, true);
  }
}

function buildDevice(id) {
  const box = el("div", "device");
  const head = el("div", "device-head");
  head.append(el("strong", "", id), el("span", "device-state"));
  const info = el("p", "hint device-info");

  const buttons = el("div", "row device-actions");
  const mk = (label, body, done, cls) => {
    const b = el("button", cls || "", label);
    b.addEventListener("click", () => sendVoiceCmd(id, body, done));
    return b;
  };
  buttons.append(mk("Listen now", { cmd: "listen" }, "Talk now"));

  const sensField = el("div", "field");
  const sensLabel = el("label", "", "Clap loudness needed ");
  const sensOut = el("output");
  sensLabel.append(sensOut);
  const sens = el("input");
  sens.type = "range"; sens.min = "12"; sens.max = "30"; sens.step = "1";
  sens.addEventListener("input", () => { sensOut.textContent = `+${sens.value} dB`; });
  sens.addEventListener("change", () => sendVoiceCmd(id, { cmd: "clap_db", value: Number(sens.value) }, "Sent to the ESP32"));
  sensField.append(sensLabel, sens,
    el("p", "hint", "How much louder than the room a clap must be. Lower it if claps from across the room are missed, " +
                    "raise it if it wakes up by itself. +20 dB by default."));

  const events = el("ul", "device-events");
  box.append(head, info, buttons, sensField, events);
  return { box, state: head.lastChild, info, sens, sensOut, events, controls: [buttons, sensField] };
}

function renderDevice(d) {
  let ui = deviceEls.get(d.id);
  if (!ui) {
    ui = buildDevice(d.id);
    deviceEls.set(d.id, ui);
    $("#voice-devices").append(ui.box);
  }
  const s = d.status || {};
  ui.state.textContent = s.online ? ` · online · ${s.state}` : " · offline";
  ui.state.className = "device-state " + (s.online ? "ok" : "muted");
  ui.controls.forEach((c) => { c.hidden = !s.online; });
  const parts = [];
  if (s.online) {
    parts.push("wakes up on 2 quick claps");
    if (s.loudest_clap !== undefined) parts.push(`loudest clap in the last 10 s: +${Number(s.loudest_clap).toFixed(0)} dB`);
    if (s.sample_rate) parts.push(`mic ${s.sample_rate} samples/s`);
    if (s.rssi) parts.push(`Wi-Fi ${s.rssi} dBm`);
    if (s.overruns) parts.push(`${s.overruns} audio overruns`);
  }
  ui.info.textContent = parts.join(" · ");
  if (s.clap_db !== undefined && document.activeElement !== ui.sens) {
    ui.sens.value = s.clap_db;
    ui.sensOut.textContent = `+${Number(s.clap_db).toFixed(0)} dB`;
  }
  ui.events.replaceChildren(...(d.events || []).slice(0, 4).map((e) =>
    el("li", "", `${timeOf(e.at)}  ${e.event.replace(/_/g, " ")}${e.detail ? ": " + e.detail : ""}`)));
}

function renderVoice(v) {
  if (!v.enabled) {
    $("#voice-broker").textContent = "Voice service off (server started with --no-voice)";
    return;
  }
  const b = v.broker;
  const [main, ...others] = b.lan_addresses;
  const out = $("#voice-broker");
  if (b.embedded) {
    out.className = "result " + (b.connected ? "ok" : "err");
    out.textContent = main ? `MQTT_HOST "${main}"   MQTT_PORT ${b.port}` : "No network address found";
  } else {
    out.className = "result " + (b.connected ? "ok" : "err");
    out.textContent = `Using the broker at ${b.host}:${b.port}` + (b.connected ? "" : " (not connected)");
  }
  const hint = [];
  if (b.embedded) hint.push("Put these in src/esp/jarvis_node/config.h. The ESP32 must be on the same network as this PC.");
  if (others.length) hint.push(`Other addresses of this PC: ${others.join(", ")}.`);
  if (b.error) hint.push(`Built-in broker: ${b.error}`);
  hint.push(`Whisper: ${v.whisper.model ?? "loading"} on ${v.whisper.device}.`);
  $("#voice-broker-hint").textContent = hint.join(" ");

  if (!v.devices.length) {
    if (!$("#voice-devices").childElementCount) $("#voice-devices").append(el("p", "hint", "No ESP32 has connected yet."));
  } else {
    $("#voice-devices").querySelector(":scope > p.hint")?.remove();
    v.devices.forEach(renderDevice);
  }

  $("#voice-log").replaceChildren(...v.transcripts.slice(0, 8).map((t) => {
    const li = el("li", t.ok ? "" : "muted");
    li.append(el("span", "when", `${timeOf(t.at)}  `));
    li.append(t.ok ? el("span", "", t.command || t.text)
                   : el("span", "", `not understood (${t.reason})${t.raw_text ? `, Whisper heard “${t.raw_text}”` : ""}`));
    li.append(el("span", "when", `  ${t.audio_seconds} s of audio, ${t.stt_seconds} s to transcribe`));
    if (t.answer_ok !== undefined) {
      li.append(t.answer_ok ? el("div", "answer", t.answer) : el("div", "answer err", t.brain_error),
                el("span", "when", `answered in ${t.brain_seconds} s · ${t.brain}`));
    }
    return li;
  }));
  if (!v.transcripts.length) $("#voice-log").append(el("li", "muted", "Nothing yet. Clap twice, then talk."));
}

async function pollVoice() {
  try {
    renderVoice(await api("GET", "/api/voice"));
  } catch {
    // server stopped: the next poll will tell
  } finally {
    setTimeout(pollVoice, 2000);
  }
}

// The API only exists when the page is served by `python -m jarvis`.
// Anywhere else (file://, VS Code Live Preview…) explain how to start it.
function showOffline() {
  $("#offline").hidden = false;
  document.body.classList.add("is-offline");
}

init().then(pollVoice).catch((e) => {
  if (location.protocol === "file:" || e instanceof TypeError || /404/.test(e.message)) showOffline();
  else toast(`Couldn't load settings: ${e.message}`, true);
});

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

function updateDirty() {
  const dirty = JSON.stringify(readForm()) !== JSON.stringify(saved);
  $("#dirty").hidden = !dirty;
  $("#save").disabled = !dirty;
  $("#brightness-out").textContent = $("[data-path='device.matrix_brightness']").value;
}

function renderKey(secrets) {
  const k = secrets.anthropic_api_key;
  const status = $("#key-status");
  status.className = "key-status " + (k.set ? "set" : "unset");
  status.textContent = k.set ? `✓ Key saved (ends in ${k.hint})` : "No key saved";
  $("#key-remove").hidden = !k.set;
}

function applyState(state) {
  saved = state.settings;
  options = state.options;
  renderKey(state.secrets);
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

$("#key-save").addEventListener("click", async () => {
  const input = $("#api-key");
  if (!input.value.trim()) return toast("Paste a key first", true);
  try {
    const state = await api("PUT", "/api/secrets/anthropic", { api_key: input.value });
    input.value = "";
    renderKey(state.secrets);
    toast("API key saved");
  } catch (e) {
    toast(e.message, true);
  }
});

$("#key-remove").addEventListener("click", async () => {
  if (!confirm("Remove the saved API key from this PC?")) return;
  try {
    renderKey((await api("DELETE", "/api/secrets/anthropic")).secrets);
    toast("API key removed");
  } catch (e) {
    toast(e.message, true);
  }
});

$("#check-claude").addEventListener("click", async () => {
  const out = $("#check-result");
  if (!$("#save").disabled) {
    out.className = "result err";
    out.textContent = "Save your changes first (the test uses the saved model).";
    return;
  }
  out.className = "result";
  out.textContent = "Testing…";
  try {
    const r = await api("POST", "/api/check/claude");
    out.className = "result " + (r.ok ? "ok" : "err");
    out.textContent = r.message;
  } catch (e) {
    out.className = "result err";
    out.textContent = e.message;
  }
});

$("#refresh-ports").addEventListener("click", loadPorts);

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
  const forget = el("button", "ghost", "Forget wake word");
  forget.addEventListener("click", () => {
    if (confirm("Delete the recorded wake word from the ESP32?")) sendVoiceCmd(id, { cmd: "forget" }, "Wake word deleted");
  });
  buttons.append(
    mk("Listen now", { cmd: "listen" }, "Talk now"),
    mk("Record wake word", { cmd: "enroll" }, "Say the wake word 3 times, with a pause between"),
    mk("Add a voice", { cmd: "enroll", append: true }, "New person: say the wake word 3 times"),
    forget,
  );

  const sensField = el("div", "field");
  const sensLabel = el("label", "", "Wake word sensitivity ");
  const sensOut = el("output");
  sensLabel.append(sensOut);
  const sens = el("input");
  sens.type = "range"; sens.min = "1"; sens.max = "1.5"; sens.step = "0.05";
  sens.addEventListener("input", () => { sensOut.textContent = Number(sens.value).toFixed(2); });
  sens.addEventListener("change", () => sendVoiceCmd(id, { cmd: "sensitivity", value: Number(sens.value) }, "Sensitivity sent"));
  sensField.append(sensLabel, sens,
    el("p", "hint", "Higher wakes up more easily, but also on words that sound alike. 1.15 by default."));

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
    parts.push(s.templates ? `${s.templates} wake word takes recorded, threshold ${Number(s.threshold).toFixed(2)}`
                           : "No wake word recorded yet: click “Record wake word” or hold BOOT");
    if (s.closest !== undefined) parts.push(`closest sound in the last 10 s: ${Number(s.closest).toFixed(2)}`);
    if (s.sample_rate) parts.push(`mic ${s.sample_rate} samples/s`);
    if (s.rssi) parts.push(`Wi-Fi ${s.rssi} dBm`);
    if (s.overruns) parts.push(`${s.overruns} audio overruns`);
  }
  ui.info.textContent = parts.join(" · ");
  if (s.sensitivity !== undefined && document.activeElement !== ui.sens) {
    ui.sens.value = s.sensitivity;
    ui.sensOut.textContent = Number(s.sensitivity).toFixed(2);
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
    return li;
  }));
  if (!v.transcripts.length) $("#voice-log").append(el("li", "muted", "Nothing yet. Say the wake word."));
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

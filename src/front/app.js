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

// The API only exists when the page is served by `python -m jarvis`.
// Anywhere else (file://, VS Code Live Preview…) explain how to start it.
function showOffline() {
  $("#offline").hidden = false;
  document.body.classList.add("is-offline");
}

init().catch((e) => {
  if (location.protocol === "file:" || e instanceof TypeError || /404/.test(e.message)) showOffline();
  else toast(`Couldn't load settings: ${e.message}`, true);
});

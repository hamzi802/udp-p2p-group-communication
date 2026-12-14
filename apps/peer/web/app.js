"use strict";

const token = document.querySelector('meta[name="peer-token"]').content;
const byId = id => document.getElementById(id);
const connection = byId("connection");
const tabs = [...document.querySelectorAll('[role="tab"]')];
const sizes = new Intl.NumberFormat(undefined, { maximumFractionDigits: 1 });
let current = null;
let busy = false;
let backendNotice = null;
let initialized = false;
const signatures = {};

async function request(path, options = {}) {
  const response = await fetch(`/api/${path}`, {
    ...options,
    headers: { "X-Peer-Token": token, ...options.headers },
  });
  const body = await response.json();
  if (!response.ok) throw new Error(body.error || `Workspace request failed (${response.status}).`);
  return body;
}

function showNotice(message, error = false) {
  byId("notice").textContent = message;
  byId("notice").classList.toggle("error", error);
}

function activate(tab) {
  for (const entry of tabs) {
    const active = entry === tab;
    entry.setAttribute("aria-selected", String(active));
    entry.tabIndex = active ? 0 : -1;
    byId(entry.getAttribute("aria-controls")).hidden = !active;
  }
}

for (const tab of tabs) {
  tab.addEventListener("click", () => activate(tab));
  tab.addEventListener("keydown", event => {
    const index = tabs.indexOf(tab);
    const next = { ArrowLeft: (index - 1 + tabs.length) % tabs.length,
      ArrowRight: (index + 1) % tabs.length, Home: 0, End: tabs.length - 1 }[event.key];
    if (next === undefined) return;
    event.preventDefault();
    activate(tabs[next]);
    tabs[next].focus();
  });
}

function element(tag, text, className) {
  const node = document.createElement(tag);
  node.textContent = text;
  if (className) node.className = className;
  return node;
}

function changed(key, value) {
  const signature = JSON.stringify(value);
  if (signatures[key] === signature) return false;
  signatures[key] = signature;
  return true;
}

function formatSize(bytes) {
  if (bytes >= 1024 ** 2) return `${sizes.format(bytes / 1024 ** 2)} MiB`;
  if (bytes >= 1024) return `${sizes.format(bytes / 1024)} KiB`;
  return `${bytes} B`;
}

function renderPeers(peers) {
  byId("peer-count").textContent = peers.length;
  if (!changed("peers", peers)) return;
  byId("peers").replaceChildren(...(peers.length ? peers.map(peer => {
    const item = element("li", "", "peer-row");
    const icon = element("span", "P", "peer-icon");
    icon.setAttribute("aria-hidden", "true");
    const details = element("div", "");
    details.append(element("strong", `Peer ${peer.id}`), element("code", peer.endpoint));
    item.append(icon, details);
    return item;
  }) : [element("li", "No connected peers", "empty-inline")]));
}

function renderFiles(files) {
  byId("file-count").textContent = files.length;
  if (!changed("files", files)) return;
  byId("files-empty").hidden = files.length > 0;
  byId("file-list").replaceChildren(...files.map(file => {
    const row = element("tr", "");
    const name = element("td", file.name);
    name.title = file.id;
    const action = element("td", "");
    const button = element("button", "Download", "quiet download");
    button.type = "button";
    button.setAttribute("aria-label", `Download ${file.name}`);
    button.addEventListener("click", () => actionRequest("download", { id: file.id }, "Download requested."));
    action.append(button);
    row.append(name, element("td", formatSize(file.size)), element("td", file.chunks), action);
    return row;
  }));
}

function renderLog(key, entries, emptyText) {
  const log = byId(key);
  if (!changed(key, [entries, emptyText])) return;
  const atBottom = log.scrollHeight - log.scrollTop - log.clientHeight < 45;
  const keys = new Set(entries.map(entry => String(entry.id)));
  for (const child of [...log.children]) {
    if (!keys.has(child.dataset.id)) child.remove();
  }
  if (!entries.length) {
    log.append(element(key === "messages" ? "p" : "li", emptyText, "empty"));
    return;
  }
  const existing = new Set([...log.children].map(child => child.dataset.id));
  for (const entry of entries) {
    if (existing.has(String(entry.id))) continue;
    const item = key === "messages"
      ? element("article", "", entry.author === "You" ? "message own" : "message")
      : element("li", entry.text);
    item.dataset.id = entry.id;
    if (key === "messages") item.append(element("strong", entry.author), element("p", entry.text));
    log.append(item);
  }
  if (atBottom) log.scrollTop = log.scrollHeight;
}

function updateControls() {
  const online = current?.status === "online";
  const offline = current?.status === "offline";
  for (const input of connection.querySelectorAll("input")) input.disabled = busy || !offline;
  byId("start").disabled = busy || !offline;
  byId("leave").disabled = busy || !["online", "starting"].includes(current?.status);
  for (const id of ["send", "pick", "refresh", "share-path"]) byId(id).disabled = busy || !online;
  byId("message").disabled = !online;
  byId("path").disabled = !online;
  for (const button of document.querySelectorAll(".download")) button.disabled = busy || !online;
}

function renderInvite(state) {
  const addresses = state.join_addresses;
  byId("invite").hidden = state.status !== "online";
  if (changed("join-addresses", addresses)) {
    const select = byId("join-address");
    select.replaceChildren(...addresses.map(address => {
      const option = element("option", `${address.endpoint} · ${address.interface}`);
      option.value = address.endpoint;
      return option;
    }));
  }
  byId("data-location").textContent = state.data_dir ? `Data: ${state.data_dir}` : "";
  byId("copy-address").disabled = !addresses.length;
}

function render(state) {
  const status = byId("status");
  status.dataset.mode = state.status;
  status.lastElementChild.textContent = {
    offline: "Offline", starting: "Starting…", leaving: "Leaving…", online: `Online · UDP ${state.port}`,
  }[state.status];
  current = state;
  if (!initialized && state.defaults) {
    for (const [key, value] of Object.entries(state.defaults)) connection.elements.namedItem(key).value = value;
    initialized = true;
  }
  renderPeers(state.peers);
  renderInvite(state);
  renderFiles(state.files);
  renderLog("messages", state.chat, state.status === "online" ? "No messages yet." : "Start a peer to send a message.");
  renderLog("activity-log", state.activity, "Peer events will appear here.");
  if (backendNotice !== state.notice) {
    backendNotice = state.notice;
    showNotice(state.notice, /failed|exited \(|cannot|could not/i.test(state.notice));
  }
  updateControls();
}

async function refreshState() {
  try {
    render(await request("state"));
  } catch (error) {
    current = null;
    backendNotice = null;
    byId("status").dataset.mode = "offline";
    byId("status").lastElementChild.textContent = "Disconnected";
    showNotice(error.message, true);
    updateControls();
  }
}

async function actionRequest(action, payload, message) {
  if (busy) return false;
  busy = true;
  updateControls();
  try {
    await request(action, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(payload) });
    if (message) showNotice(message);
    await refreshState();
    return true;
  } catch (error) {
    showNotice(error.message, true);
    return false;
  } finally {
    busy = false;
    updateControls();
  }
}

connection.addEventListener("submit", event => {
  event.preventDefault();
  actionRequest("start", Object.fromEntries(new FormData(connection)), "Starting peer…");
});
byId("leave").addEventListener("click", () => actionRequest("leave", {}, "Leaving the group…"));
byId("copy-address").addEventListener("click", async () => {
  const endpoint = byId("join-address").value;
  if (!endpoint) return;
  try {
    await navigator.clipboard.writeText(endpoint);
    showNotice(`Copied ${endpoint}. Paste it into Join a group on the other peer.`);
  } catch {
    showNotice(`Enter ${endpoint} in Join a group on the other peer.`);
  }
});
byId("composer").addEventListener("submit", async event => {
  event.preventDefault();
  const field = byId("message");
  const message = field.value;
  if (await actionRequest("chat", { message }) && field.value === message) field.value = "";
  if (!field.disabled) field.focus();
});
byId("refresh").addEventListener("click", () => actionRequest("refresh", {}, "Catalog refresh requested."));
byId("pick").addEventListener("click", () => byId("upload").click());
byId("upload").addEventListener("change", async event => {
  const file = event.target.files[0];
  if (!file || busy) return;
  busy = true;
  updateControls();
  showNotice(`Preparing ${file.name} for sharing…`);
  try {
    await request("upload", { method: "POST", body: file, headers: {
      "Content-Type": "application/octet-stream", "X-Peer-Filename": encodeURIComponent(file.name),
    } });
    showNotice(`Sharing ${file.name}…`);
    await refreshState();
  } catch (error) {
    showNotice(error.message, true);
  } finally {
    event.target.value = "";
    busy = false;
    updateControls();
  }
});
byId("path-form").addEventListener("submit", async event => {
  event.preventDefault();
  const input = byId("path");
  if (await actionRequest("share-path", { path: input.value }, "Share requested.")) input.value = "";
});

updateControls();
(async function poll() {
  if (!busy) await refreshState();
  setTimeout(poll, 900);
})();

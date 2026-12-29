"use strict";

const SERVICE_UUID = "5373be34-d9fa-4974-b0fc-70564db1a5d4";
const TELEMETRY_UUID = "df2e911c-a4c4-4f93-8abd-a5a0a0f1bd63";
const SETTINGS_UUID = "a2fcb908-f39e-434b-9607-6d778b2d53e2";
const NO_DISTANCE = 0xffff;
const relayFromIPhone = new URLSearchParams(window.location.search).get("relay") === "iphone";
const dashboard = !relayFromIPhone && document.documentElement.dataset.mode === "dashboard";
const localDashboard = dashboard && location.protocol === "http:" && ["127.0.0.1", "localhost"].includes(location.hostname);
const connectionStatus = document.querySelector("#connection-status");
const relayStatus = document.querySelector("#relay-status");
const connectButton = document.querySelector("#connect");
const settingsCard = document.querySelector("#settings-card");
const settingsForm = document.querySelector("#settings-form");
const fields = document.querySelector("#thresholds");
const depthInput = document.querySelector("#depth-cm");
const obstacleInput = document.querySelector("#obstacle-cm");
const settingsStatus = document.querySelector("#settings-status");
const connectedDevice = document.querySelector("#connected-device");
const lastSeen = document.querySelector("#last-seen");
const historyBody = document.querySelector("#history");
const historyStatus = document.querySelector("#history-status");
const readingIDs = ["depth", "depth-threshold", "sensor", "depth-alert", "distance", "obstacle-range", "obstacle-threshold", "ultrasonic", "obstacle-alert", "system", "motor-output", "buzzer-output", "tft", "battery"];
const cmFormatter = new Intl.NumberFormat("vi-VN", { minimumFractionDigits: 1, maximumFractionDigits: 1 });
const dateFormatter = new Intl.DateTimeFormat("vi-VN", { dateStyle: "short", timeStyle: "medium" });

let device = null;
let telemetry = null;
let settings = null;
let upload = null;
let restartAccepted = false;
let restartTimeout;
let dashboardSample = null;
let dashboardCommand = null;
let submitting = false;
let directConnecting = false;
let lastDirectReadingAt = 0;
let dashboardError = "";
let lastSettingsKey = "";
let lastHistoryID = null;

function setText(id, text) {
  document.getElementById(id).textContent = text;
}

function parsePacket(packet) {
  const v2 = packet.byteLength === 12 && packet.getUint8(5) === 2;
  const v3 = packet.byteLength === 16 && packet.getUint8(5) === 3 && packet.getUint8(10) <= 3;
  const v4 = packet.byteLength === 17 && packet.getUint8(5) === 4 && packet.getUint8(10) <= 3 &&
    (packet.getUint8(16) <= 100 || packet.getUint8(16) === 255);
  if (packet.byteLength !== 5 && !v2 && !v3 && !v4) return null;
  const readDistance = (offset) => {
    const value = packet.getUint16(offset, true);
    return value === NO_DISTANCE ? null : value / 10;
  };
  const flags = packet.getUint8(2);
  const sensorFlags = v2 || v3 || v4 ? packet.getUint8(11) : null;
  const tof = v2 || v3 || v4 ? readDistance(6) : null;
  const ground = v2 || v3 || v4 ? readDistance(8) : null;
  const tofValid = sensorFlags !== null && (sensorFlags & 7) === 7;
  return {
    obstacle: readDistance(0), tof, ground,
    depth: tofValid && tof !== null && ground !== null ? tof - ground : null,
    flags, sensorFlags, tofValid,
    ultrasonicValid: sensorFlags === null ? null : (sensorFlags & 8) !== 0,
    depthAlert: v3 || v4 ? (packet.getUint8(10) & 1) !== 0 : null,
    obstacleAlert: v3 || v4 ? (packet.getUint8(10) & 2) !== 0 : null,
    thresholds: v3 || v4 ? { depthCm: packet.getUint16(12, true), obstacleCm: packet.getUint16(14, true) } : null,
    batteryPercent: v4 && packet.getUint8(16) <= 100 ? packet.getUint8(16) : null,
  };
}

function formatDistance(value, valid = true) {
  return value === null ? "—" : `${cmFormatter.format(value)} cm${valid === false ? " (mẫu cũ)" : ""}`;
}

function alertStatus(active, enabled = true) {
  if (!enabled) return "Tạm dừng";
  return active === null ? "—" : active ? "Đang cảnh báo" : "Yên lặng";
}

function renderReadings(reading) {
  if (!reading) {
    for (const id of readingIDs) setText(id, "—");
    return;
  }
  const { flags, sensorFlags } = reading;
  const enabled = (flags & 1) !== 0;
  setText("system", enabled ? "Bật" : "Tạm dừng");
  setText("depth", formatDistance(reading.depth));
  setText("depth-threshold", reading.thresholds ? `${reading.thresholds.depthCm} cm` : "Firmware cũ");
  setText("distance", formatDistance(reading.obstacle, reading.ultrasonicValid));
  const validObstacle = reading.ultrasonicValid && reading.obstacle !== null && reading.thresholds;
  const range = validObstacle && reading.obstacle * 2 <= reading.thresholds.obstacleCm ? "Gần" : "Xa";
  setText("obstacle-range", validObstacle ? range : "—");
  setText("obstacle-threshold", reading.thresholds ? `${reading.thresholds.obstacleCm} cm` : "Firmware cũ");
  setText("depth-alert", alertStatus(reading.depthAlert, enabled));
  setText("obstacle-alert", alertStatus(reading.obstacleAlert, enabled));
  let tofStatus = "Firmware cũ";
  if (sensorFlags !== null) {
    if (!(sensorFlags & 1)) tofStatus = "Lỗi khởi tạo";
    else if (!(sensorFlags & 2)) tofStatus = "Chưa có dữ liệu mới";
    else tofStatus = reading.tofValid ? "Đang đo" : "Mẫu đo không hợp lệ";
  }
  setText("sensor", tofStatus);
  setText("ultrasonic", reading.ultrasonicValid === null ? "—" : reading.ultrasonicValid ? "Đang đo" : "Không có vật cản hợp lệ");
  setText("motor-output", flags & 4 ? "Sẵn sàng" : "Lỗi khởi tạo");
  setText("buzzer-output", flags & 8 ? "Sẵn sàng" : "Lỗi khởi tạo");
  setText("tft", sensorFlags === null ? "—" : sensorFlags & 16 ? "Sẵn sàng" : "Lỗi khởi tạo");
  setText("battery", reading.batteryPercent === null ? "Chưa có dữ liệu" : `${reading.batteryPercent}%`);
}

function sampleReading(sample) {
  return sample ? parsePacket(new DataView(Uint8Array.from(sample.packet).buffer)) : null;
}

function shortDevice(id) {
  return id ? `ESP32-S3 · ${id.slice(0, 8)}` : "ESP32-S3";
}

function sourceName(source) {
  if (source === "mac") return "Mac · BLE";
  return source === "android" ? "Android" : "iPhone";
}

function appendRow(body, values) {
  const row = document.createElement("tr");
  for (const value of values) {
    const cell = document.createElement("td");
    cell.textContent = value;
    row.append(cell);
  }
  body.append(row);
}

function renderHistory(history) {
  const newestID = history[0]?.id ?? null;
  if (newestID === lastHistoryID && historyBody.childElementCount > 0) return;
  lastHistoryID = newestID;
  historyBody.replaceChildren();
  historyStatus.textContent = history.length ? `${history.length} mẫu gần nhất từ SQLite.` : "Chưa có dữ liệu trong SQLite.";
  for (const sample of history) {
    const reading = sampleReading(sample);
    if (!reading) continue;
    appendRow(historyBody, [
      dateFormatter.format(new Date(sample.receivedAt * 1000)),
      shortDevice(sample.deviceId),
      sourceName(sample.source),
      reading.depth === null ? "—" : cmFormatter.format(reading.depth),
      reading.obstacle === null || reading.ultrasonicValid === false ? "—" : cmFormatter.format(reading.obstacle),
      alertStatus(reading.depthAlert, (reading.flags & 1) !== 0),
      alertStatus(reading.obstacleAlert, (reading.flags & 1) !== 0),
    ]);
  }
}

const alertLabels = { near: "Vật cản gần", far: "Vật cản xa", depth: "Độ sâu" };
const alertsBody = document.getElementById("alerts");
const latestAlerts = document.getElementById("alerts-latest");
const olderAlerts = document.getElementById("alerts-older");
let nextBefore = null;
let alertsTimer;
let loadingAlerts = false;

async function loadAlerts(before = null) {
  if (loadingAlerts) return;
  clearTimeout(alertsTimer);
  loadingAlerts = true;
  try {
    const url = before ? `/api/alerts?before=${before}` : "/api/alerts";
    const response = await fetch(url, { cache: "no-store", signal: AbortSignal.timeout(3000) });
    if (!response.ok) throw new Error("Alerts unavailable");
    const { counts, events, nextBefore: cursor } = await response.json();
    for (const kind of Object.keys(alertLabels)) {
      setText(`${kind}-total`, counts[kind].total);
      setText(`${kind}-recent`, `${counts[kind].last24h} lần trong 24 giờ qua`);
    }
    alertsBody.replaceChildren();
    for (const event of events) {
      appendRow(alertsBody, [
        dateFormatter.format(new Date(event.receivedAt * 1000)),
        alertLabels[event.kind],
        event.distanceCm === null ? "—" : cmFormatter.format(event.distanceCm),
        event.thresholdCm,
        shortDevice(event.deviceId),
        sourceName(event.source),
      ]);
    }
    nextBefore = cursor;
    latestAlerts.hidden = !before;
    olderAlerts.hidden = !nextBefore;
    document.getElementById("alerts-table").hidden = !events.length;
    setText("alerts-status", events.length ? "" : "Chưa có cảnh báo nào được ghi.");
  } catch (error) {
    setText("alerts-status", "Không tải được lịch sử cảnh báo.");
  } finally {
    loadingAlerts = false;
    if (!before) alertsTimer = setTimeout(loadAlerts, 5000);
  }
}

function fillThresholds(values, key) {
  if (!values || lastSettingsKey === key) return;
  depthInput.value = values.depthCm;
  obstacleInput.value = values.obstacleCm;
  lastSettingsKey = key;
}

function validThresholds(values) {
  return Number.isInteger(values.depthCm) && values.depthCm >= 4 && values.depthCm <= 400 &&
    Number.isInteger(values.obstacleCm) && values.obstacleCm >= 4 && values.obstacleCm <= 200;
}

function enteredThresholds() {
  return { depthCm: depthInput.valueAsNumber, obstacleCm: obstacleInput.valueAsNumber };
}

function updateDashboardSettings() {
  const reading = sampleReading(dashboardSample);
  const values = reading?.thresholds;
  const pending = dashboardCommand?.status === "pending";
  const command = dashboardCommand?.deviceId === dashboardSample?.deviceId || pending ? dashboardCommand : null;
  const canConfigure = ["iphone", "android"].includes(dashboardSample?.source) && dashboardSample.deviceId && values;
  fields.disabled = submitting || pending || !canConfigure;
  if (values && dashboardSample.deviceId) {
    fillThresholds(values, `${dashboardSample.deviceId}:${values.depthCm}:${values.obstacleCm}`);
  }
  if (submitting) return;
  if (dashboardError) {
    settingsStatus.textContent = dashboardError;
    return;
  }
  if (command?.status === "pending") {
    settingsStatus.textContent = "Đang chờ CaneRelay gửi cấu hình và ESP32-S3 áp dụng…";
  } else if (!canConfigure) {
    settingsStatus.textContent = "Kết nối Bluetooth trực tiếp trên Mac hoặc gửi dữ liệu từ CaneRelay để điều chỉnh ngưỡng.";
  } else if (command?.status === "applied" && command.depthCm === values.depthCm && command.obstacleCm === values.obstacleCm) {
    settingsStatus.textContent = "ESP32-S3 đã áp dụng hai ngưỡng.";
  } else if (["failed", "timeout", "cancelled"].includes(command?.status)) {
    settingsStatus.textContent = "Cấu hình chưa được xác nhận. Kiểm tra kết nối rồi thử lại.";
  } else {
    settingsStatus.textContent = "Đã đọc hai ngưỡng đang dùng.";
  }
}

async function refreshDashboard() {
  try {
    const response = await fetch("/api/dashboard", { cache: "no-store", signal: AbortSignal.timeout(2500) });
    if (!response.ok) throw new Error("Dashboard unavailable");
    const data = await response.json();
    dashboardSample = data.latest;
    dashboardCommand = data.command;
    renderHistory(data.history);
    if (device?.gatt.connected) {
      if (lastDirectReadingAt && Date.now() - lastDirectReadingAt > 3000) {
        renderReadings(null);
        connectionStatus.textContent = "Bluetooth đã kết nối, đang chờ số đo mới.";
      }
    } else if (!directConnecting) {
      renderReadings(sampleReading(dashboardSample));
      connectionStatus.textContent = dashboardSample
        ? `Đang nhận dữ liệu từ ${sourceName(dashboardSample.source)}.`
        : "Chưa có thiết bị gửi dữ liệu.";
      connectedDevice.textContent = dashboardSample ? shortDevice(dashboardSample.deviceId) : "—";
      lastSeen.textContent = dashboardSample ? dateFormatter.format(new Date(dashboardSample.receivedAt * 1000)) : "—";
    }
  } catch (error) {
    dashboardSample = null;
    dashboardCommand = null;
    if (!directConnecting && !device?.gatt.connected) {
      renderReadings(null);
      connectionStatus.textContent = "Mất kết nối với bộ nhận trên Mac.";
      connectedDevice.textContent = "—";
      lastSeen.textContent = "—";
    }
  }
  if (!directConnecting && !device?.gatt.connected) updateDashboardSettings();
  setTimeout(refreshDashboard, 500);
}

async function saveDashboardSettings(values) {
  if (!dashboardSample?.deviceId || submitting) return;
  submitting = true;
  dashboardError = "";
  fields.disabled = true;
  settingsStatus.textContent = "Đang gửi cấu hình…";
  try {
    const response = await fetch("/api/settings", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ ...values, deviceId: dashboardSample.deviceId }),
      signal: AbortSignal.timeout(3000),
    });
    const result = await response.json();
    if (!response.ok) throw new Error(result.error ?? "Không gửi được cấu hình.");
    dashboardCommand = result;
  } catch (error) {
    dashboardError = error.message;
    submitting = false;
    if (!directConnecting && !device?.gatt.connected) updateDashboardSettings();
    return;
  }
  submitting = false;
  if (!directConnecting && !device?.gatt.connected) updateDashboardSettings();
}

function updateReadings(event) {
  const packet = event.target.value;
  const reading = parsePacket(packet);
  if (!reading) return;
  lastDirectReadingAt = Date.now();
  connectionStatus.textContent = "Đã kết nối với ESP32-S3.";
  renderReadings(reading);
  lastSeen.textContent = dateFormatter.format(new Date());
  if (relayFromIPhone || localDashboard) sendReadingToMac(packet);
}

async function sendReadingToMac(packet) {
  if (upload) return;
  const controller = new AbortController();
  upload = controller;
  const timeout = setTimeout(() => controller.abort(), 3000);
  try {
    const headers = { "Content-Type": "application/octet-stream" };
    if (localDashboard && device) headers["X-Cane-Device-ID"] = device.id;
    const response = await fetch(localDashboard ? "/api/local-telemetry" : "/api/telemetry", {
      method: "POST", headers,
      body: packet, signal: controller.signal,
    });
    if (upload !== controller) return;
    if (response.status === 204 || response.ok) relayStatus.textContent = localDashboard ? "Đã lưu dữ liệu vào SQLite." : "Mac đang nhận dữ liệu.";
    else if (response.status === 401 || response.status === 403) relayStatus.textContent = localDashboard
      ? "Server từ chối dữ liệu Bluetooth trên Mac."
      : "Kiểm tra hai máy đang dùng cùng tài khoản Tailscale.";
    else relayStatus.textContent = `Bộ nhận trên Mac trả lỗi HTTP ${response.status}.`;
  } catch (error) {
    if (upload === controller) relayStatus.textContent = localDashboard
      ? "Chưa lưu được vào SQLite. Kiểm tra server MacBook."
      : "Chưa gửi được dữ liệu. Kiểm tra Tailscale và bộ nhận trên Mac.";
  } finally {
    clearTimeout(timeout);
    if (upload === controller) upload = null;
  }
}

function clearConnection() {
  telemetry?.removeEventListener("characteristicvaluechanged", updateReadings);
  telemetry = null;
  settings = null;
  fields.disabled = true;
  lastSettingsKey = "";
  lastDirectReadingAt = 0;
  settingsForm.reset();
  upload?.abort();
  upload = null;
  clearTimeout(restartTimeout);
  restartAccepted = false;
  if (device) {
    device.removeEventListener("gattserverdisconnected", handleDisconnect);
    if (device.gatt.connected) device.gatt.disconnect();
    device = null;
  }
  renderReadings(null);
  connectedDevice.textContent = "—";
  lastSeen.textContent = "—";
  if (relayFromIPhone || localDashboard) relayStatus.textContent = "Chưa gửi dữ liệu.";
  if (localDashboard) relayStatus.hidden = true;
  connectButton.textContent = relayFromIPhone ? "Kết nối ESP32 và gửi về Mac" : localDashboard ? "Kết nối Bluetooth trực tiếp" : "Kết nối Bluetooth";
}

function handleDisconnect() {
  const wasRestarting = restartAccepted;
  clearConnection();
  connectButton.disabled = false;
  connectionStatus.textContent = wasRestarting ? "ESP32-S3 đã ngắt Bluetooth để khởi động lại." : "Đã ngắt kết nối.";
  settingsStatus.textContent = wasRestarting ? "Kết nối lại để kiểm tra ngưỡng đã lưu." : "Kết nối ESP32-S3 để đọc ngưỡng đang dùng.";
}

async function loadSettings(service) {
  try {
    const characteristic = await service.getCharacteristic(SETTINGS_UUID);
    const packet = await characteristic.readValue();
    if (packet.byteLength !== 5) throw new Error("Firmware cũ");
    const values = { depthCm: packet.getUint16(1, true), obstacleCm: packet.getUint16(3, true) };
    if (!validThresholds(values)) throw new Error("Ngưỡng không hợp lệ");
    fillThresholds(values, `${values.depthCm}:${values.obstacleCm}`);
    settings = characteristic;
    settingsStatus.textContent = "Đã đọc hai ngưỡng từ ESP32-S3.";
  } catch (error) {
    settingsStatus.textContent = "Cần firmware hỗ trợ hai ngưỡng cảnh báo.";
  }
}

async function connect() {
  directConnecting = true;
  dashboardError = "";
  if (localDashboard) relayStatus.hidden = false;
  connectButton.disabled = true;
  connectionStatus.textContent = "Chọn ESP32-S3 trong danh sách Bluetooth.";
  try {
    device = await navigator.bluetooth.requestDevice({ filters: [{ services: [SERVICE_UUID] }] });
    device.addEventListener("gattserverdisconnected", handleDisconnect);
    const server = await device.gatt.connect();
    const service = await server.getPrimaryService(SERVICE_UUID);
    if (!relayFromIPhone) await loadSettings(service);
    telemetry = await service.getCharacteristic(TELEMETRY_UUID);
    telemetry.addEventListener("characteristicvaluechanged", updateReadings);
    await telemetry.startNotifications();
    if (!server.connected) throw new Error("GATT disconnected");
    connectedDevice.textContent = device.name || "ESP32-S3";
    lastDirectReadingAt = Date.now();
    connectButton.textContent = "Ngắt kết nối";
    fields.disabled = !settings;
    connectionStatus.textContent = "Đã kết nối với ESP32-S3.";
  } catch (error) {
    clearConnection();
    connectionStatus.textContent = "Kết nối thất bại. Kiểm tra Bluetooth và thử lại.";
  } finally {
    directConnecting = false;
    connectButton.disabled = false;
  }
}

async function saveDirectSettings(values) {
  if (!settings) return;
  const request = new DataView(new ArrayBuffer(4));
  request.setUint16(0, values.depthCm, true);
  request.setUint16(2, values.obstacleCm, true);
  const characteristic = settings;
  fields.disabled = true;
  connectButton.disabled = true;
  settingsStatus.textContent = "Đang lưu cấu hình qua Bluetooth…";
  try {
    await characteristic.writeValueWithResponse(request);
    const response = await characteristic.readValue();
    if (response.byteLength !== 5 || response.getUint8(0) !== 1 ||
        response.getUint16(1, true) !== values.depthCm || response.getUint16(3, true) !== values.obstacleCm) {
      throw new Error("Settings not confirmed");
    }
    restartAccepted = true;
    settingsStatus.textContent = "Đã lưu hai ngưỡng. ESP32-S3 đang khởi động lại.";
    restartTimeout = setTimeout(() => {
      if (!restartAccepted) return;
      settingsStatus.textContent = "Hãy kết nối lại để kiểm tra ngưỡng.";
      connectButton.disabled = false;
    }, 5000);
  } catch (error) {
    if (settings === characteristic) settingsStatus.textContent = "Chưa xác nhận được thao tác lưu. Kiểm tra ghép đôi Bluetooth và kết nối lại.";
  } finally {
    if (!restartAccepted && settings === characteristic) {
      fields.disabled = false;
      connectButton.disabled = false;
    }
  }
}

settingsForm.addEventListener("submit", (event) => {
  event.preventDefault();
  if (fields.disabled) return;
  const values = enteredThresholds();
  if (!validThresholds(values)) {
    settingsStatus.textContent = "Độ sâu từ 4–400 cm, vật cản từ 4–200 cm.";
    return;
  }
  if (dashboard && !device?.gatt.connected) saveDashboardSettings(values);
  else saveDirectSettings(values);
});

settingsForm.addEventListener("input", () => { dashboardError = ""; });

if (dashboard) {
  connectButton.hidden = !localDashboard;
  if (localDashboard) {
    connectButton.textContent = "Kết nối Bluetooth trực tiếp";
  }
  document.getElementById("history-card").hidden = false;
  document.getElementById("alerts-card").hidden = false;
  latestAlerts.addEventListener("click", () => loadAlerts());
  olderAlerts.addEventListener("click", () => loadAlerts(nextBefore));
  loadAlerts();
  refreshDashboard();
} else {
  if (relayFromIPhone) {
    relayStatus.hidden = false;
    settingsCard.hidden = true;
    connectButton.textContent = "Kết nối ESP32 và gửi về Mac";
  }
}
if (!dashboard || localDashboard) {
  if (!window.isSecureContext || !navigator.bluetooth) {
    connectButton.disabled = true;
    if (dashboard) {
      relayStatus.hidden = false;
      relayStatus.textContent = "Mở dashboard bằng Chrome để kết nối Bluetooth trực tiếp trên Mac.";
    } else {
      connectionStatus.textContent = "Mở trang trong trình duyệt hỗ trợ Web Bluetooth.";
    }
  } else {
    connectButton.addEventListener("click", () => {
      if (device?.gatt.connected) handleDisconnect();
      else connect();
    });
  }
}

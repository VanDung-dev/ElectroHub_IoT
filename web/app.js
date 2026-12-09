"use strict";

const SERVICE_UUID = "5373be34-d9fa-4974-b0fc-70564db1a5d4";
const TELEMETRY_UUID = "df2e911c-a4c4-4f93-8abd-a5a0a0f1bd63";
const SETTINGS_UUID = "a2fcb908-f39e-434b-9607-6d778b2d53e2";
const NO_DISTANCE = 0xffff;
const fromIPhone = window.location.pathname === "/iphone";
const relayFromIPhone = !fromIPhone && new URLSearchParams(window.location.search).get("relay") === "iphone";
const connectLabel = relayFromIPhone ? "Kết nối ESP32 và gửi về Mac" : "Kết nối Bluetooth";
const relayCodePattern = /^[A-Za-z0-9_-]{32}$/;

const connectButton = document.querySelector("#connect");
const connectionStatus = document.querySelector("#connection-status");
const settingsSection = document.querySelector("#distance-settings");
const relayCode = document.querySelector("#relay-code");
const relayStatus = document.querySelector("#relay-status");
const distance = document.querySelector("#distance");
const system = document.querySelector("#system");
const sensor = document.querySelector("#sensor");
const zone = document.querySelector("#zone");
const motor = document.querySelector("#motor");
const motorOutput = document.querySelector("#motor-output");
const buzzerOutput = document.querySelector("#buzzer-output");
const buttonStatus = document.querySelector("#button-status");
const settingsForm = document.querySelector("#settings-form");
const settingsFields = document.querySelector("#thresholds");
const settingsStatus = document.querySelector("#settings-status");
const thresholdInputs = [...settingsFields.querySelectorAll("input")];
const defaultThresholds = [200, 150, 100, 50];
const cmFormatter = new Intl.NumberFormat("vi-VN", {
  minimumFractionDigits: 1,
  maximumFractionDigits: 1,
});

let device = null;
let telemetry = null;
let settings = null;
let relayUpload = null;
let rejectedRelayCode = "";
let activeThresholds = defaultThresholds;
let restartAccepted = false;
let restartTimeout;

function updateReadings(event) {
  const packet = event.target.value;
  renderReadings(packet);
  if (relayFromIPhone && packet.byteLength === 5) sendReadingToMac(packet);
}

async function sendReadingToMac(packet) {
  const code = relayCode.value.trim();
  if (relayUpload || code === rejectedRelayCode || !relayCodePattern.test(code)) return;

  const upload = new AbortController();
  relayUpload = upload;
  const timeout = setTimeout(() => upload.abort(), 3000);
  let status;

  try {
    const response = await fetch("/api/telemetry", {
      method: "POST",
      headers: {
        "Authorization": `Bearer ${code}`,
        "Content-Type": "application/octet-stream",
      },
      body: packet,
      signal: upload.signal,
    });
    if (relayUpload !== upload) return;

    if (response.status === 401) {
      rejectedRelayCode = code;
      relayCode.disabled = false;
      status = "Mã sai hoặc đã hết phiên. Nhập mã hiện tại từ Terminal trên Mac.";
    } else if (response.status === 204) {
      relayCode.disabled = true;
      status = "Mac đang nhận dữ liệu.";
    } else {
      status = `Bộ nhận trên Mac trả lỗi HTTP ${response.status}.`;
    }
  } catch (error) {
    status = "Chưa gửi được dữ liệu. Kiểm tra Tailscale và bộ nhận trên Mac.";
  } finally {
    clearTimeout(timeout);
    if (relayUpload === upload) {
      relayUpload = null;
      if (relayStatus.textContent !== status) relayStatus.textContent = status;
    }
  }
}

function renderReadings(packet) {
  if (packet.byteLength !== 5) return;

  const distanceMm = packet.getUint16(0, true);
  const flags = packet.getUint8(2);
  const extendedStatus = (flags & 0x80) !== 0;
  const receiving = (flags & 0x20) !== 0;
  const validReading = receiving && (flags & 0x40) !== 0;
  const motorPower = packet.getUint8(4);
  const [farCm, midCm, , nearCm] = activeThresholds;
  const zoneLabels = (fromIPhone || relayFromIPhone) ? ["Xa", "Bíp chậm", "Bíp nhanh", "Cảnh báo liên tục"] : [
    `Từ ${farCm} cm`,
    `${midCm} đến dưới ${farCm} cm`,
    `Trên ${nearCm} đến dưới ${midCm} cm`,
    `Từ ${nearCm} cm trở xuống`,
  ];

  distance.textContent = distanceMm === NO_DISTANCE
    ? "Chưa có số đo hợp lệ"
    : `${cmFormatter.format(distanceMm / 10)} cm`;
  if (extendedStatus && !validReading && distanceMm !== NO_DISTANCE) {
    distance.textContent += " (số đo trước)";
  }
  system.textContent = flags & 0x01 ? "Bật" : "Tắt";
  if (!(flags & 0x02)) {
    sensor.textContent = "Lỗi khởi tạo";
  } else if (!extendedStatus) {
    sensor.textContent = "Đã khởi tạo";
  } else if (!receiving) {
    sensor.textContent = "Chưa nhận dữ liệu mới";
  } else {
    sensor.textContent = validReading ? "Đang đo" : "Mẫu đo gần nhất không hợp lệ";
  }
  zone.textContent = zoneLabels[packet.getInt8(3)] ?? "—";
  motor.textContent = `${motorPower} / 255`;

  if (extendedStatus) {
    motorOutput.textContent = flags & 0x04 ? "PWM sẵn sàng" : "Lỗi khởi tạo PWM";
    buzzerOutput.textContent = flags & 0x08 ? "PWM sẵn sàng" : "Lỗi khởi tạo PWM";
    buttonStatus.textContent = flags & 0x10 ? "Đã ghi nhận lần nhấn" : "Chưa ghi nhận lần nhấn";
  }
}

function clearReadings() {
  for (const reading of [distance, system, sensor, zone, motor, motorOutput, buzzerOutput, buttonStatus]) {
    reading.textContent = "—";
  }
}

function clearConnection() {
  telemetry?.removeEventListener("characteristicvaluechanged", updateReadings);
  telemetry = null;
  settings = null;
  activeThresholds = defaultThresholds;
  settingsFields.disabled = true;
  settingsForm.reset();

  relayUpload?.abort();
  relayUpload = null;
  rejectedRelayCode = "";
  if (relayFromIPhone) {
    relayCode.disabled = false;
    relayStatus.textContent = "Chưa gửi dữ liệu.";
  }

  clearTimeout(restartTimeout);
  restartAccepted = false;

  if (device) {
    device.removeEventListener("gattserverdisconnected", handleDisconnect);
    if (device.gatt.connected) device.gatt.disconnect();
    device = null;
  }

  clearReadings();
  connectButton.textContent = connectLabel;
}

function handleDisconnect() {
  const wasRestarting = restartAccepted;
  clearConnection();
  connectButton.disabled = false;
  connectionStatus.textContent = wasRestarting
    ? "ESP32-S3 đã ngắt Bluetooth để khởi động lại."
    : "Đã ngắt kết nối.";
  settingsStatus.textContent = wasRestarting
    ? "Kết nối lại để kiểm tra các ngưỡng đã lưu."
    : "Kết nối ESP32-S3 để đọc các ngưỡng đang dùng.";
}

async function loadSettings(service) {
  try {
    const characteristic = await service.getCharacteristic(SETTINGS_UUID);
    const packet = await characteristic.readValue();
    if (packet.byteLength !== 9) throw new Error("Invalid settings packet");

    activeThresholds = thresholdInputs.map((input, index) => {
      const value = packet.getUint16(1 + index * 2, true);
      input.value = value;
      return value;
    });
    settings = characteristic;
    settingsStatus.textContent = "";
  } catch (error) {
    settingsStatus.textContent = error.name === "NotFoundError"
      ? "Firmware hiện tại chưa hỗ trợ chỉnh ngưỡng."
      : "Không đọc được cài đặt từ ESP32-S3.";
  }
}

async function connect() {
  if (relayFromIPhone) {
    if (!relayCodePattern.test(relayCode.value.trim())) {
      relayStatus.textContent = "Nhập mã gửi dữ liệu 32 ký tự từ Terminal trên Mac.";
      relayCode.focus();
      return;
    }
    relayCode.disabled = true;
  }

  connectButton.disabled = true;
  connectionStatus.textContent = "Chọn ESP32-S3 trong danh sách Bluetooth.";
  let selectedDevice;

  try {
    selectedDevice = await navigator.bluetooth.requestDevice({
      filters: [{ services: [SERVICE_UUID] }],
    });
    device = selectedDevice;
    device.addEventListener("gattserverdisconnected", handleDisconnect);
    connectionStatus.textContent = "Đang kết nối với ESP32-S3…";

    const server = await device.gatt.connect();
    const service = await server.getPrimaryService(SERVICE_UUID);
    if (!relayFromIPhone) await loadSettings(service);
    telemetry = await service.getCharacteristic(TELEMETRY_UUID);
    if (relayFromIPhone) relayStatus.textContent = "Đang chờ gói đo từ ESP32-S3…";
    telemetry.addEventListener("characteristicvaluechanged", updateReadings);
    await telemetry.startNotifications();
    if (!server.connected) throw new Error("GATT disconnected");

    connectButton.textContent = "Ngắt kết nối";
    settingsFields.disabled = !settings;
    connectionStatus.textContent = "Đã kết nối với ESP32-S3.";
  } catch (error) {
    clearConnection();
    connectionStatus.textContent = !selectedDevice && error.name === "NotFoundError"
      ? "Chưa chọn thiết bị. Hãy bật ESP32-S3 và thử lại."
      : "Kết nối thất bại. Kiểm tra Bluetooth và thử lại.";
    settingsStatus.textContent = "Kết nối ESP32-S3 để đọc các ngưỡng đang dùng.";
  } finally {
    connectButton.disabled = false;
  }
}

settingsForm.addEventListener("submit", async (event) => {
  event.preventDefault();
  if (!settings || settingsFields.disabled) return;

  const values = thresholdInputs.map((input) => input.valueAsNumber);
  const [farCm, midCm, vibrationCm, nearCm] = values;
  if (!values.every((value) => Number.isInteger(value) && value >= 4 && value <= 400) ||
      !(nearCm < vibrationCm && vibrationCm < midCm && midCm < farCm)) {
    settingsStatus.textContent =
      "Nhập số nguyên từ 4 đến 400 cm theo thứ tự: cảnh báo liên tục < bắt đầu rung < bíp nhanh < giới hạn cảnh báo.";
    return;
  }

  const request = new DataView(new ArrayBuffer(8));
  values.forEach((value, index) => request.setUint16(index * 2, value, true));
  const characteristic = settings;
  settingsFields.disabled = true;
  connectButton.disabled = true;
  settingsStatus.textContent =
    "Đang lưu. Nếu máy yêu cầu ghép đôi, nhập mã mặc định trong hướng dẫn.";

  try {
    await characteristic.writeValueWithResponse(request);
    const response = await characteristic.readValue();
    if (response.byteLength !== 9) throw new Error("Invalid settings result");

    const result = response.getUint8(0);
    if (result === 2) {
      settingsStatus.textContent = "ESP32-S3 từ chối các ngưỡng đã nhập.";
      return;
    }
    if (result === 3) {
      settingsStatus.textContent = "ESP32-S3 không ghi được cài đặt vào bộ nhớ.";
      return;
    }
    if (result !== 1 ||
        !values.every((value, index) => response.getUint16(1 + index * 2, true) === value)) {
      throw new Error("Settings not confirmed");
    }

    restartAccepted = true;
    settingsStatus.textContent = "Đã lưu các ngưỡng. ESP32-S3 đang khởi động lại.";
    restartTimeout = setTimeout(() => {
      if (!restartAccepted) return;
      settingsStatus.textContent = "Đã lưu. Hãy kết nối lại để kiểm tra khởi động và các ngưỡng.";
      connectButton.disabled = false;
    }, 5000);
  } catch (error) {
    if (settings === characteristic) {
      settingsStatus.textContent =
        "Chưa xác nhận được thao tác lưu. Kiểm tra ghép đôi Bluetooth và kết nối lại.";
    } else if (!device) {
      settingsStatus.textContent = "Mất kết nối khi lưu. Kết nối lại để kiểm tra các ngưỡng.";
    }
  } finally {
    if (!restartAccepted && settings === characteristic) {
      settingsFields.disabled = false;
      connectButton.disabled = false;
    }
  }
});

async function refreshPhoneReadings() {
  let status;
  try {
    const response = await fetch("/api/telemetry", {
      cache: "no-store",
      signal: AbortSignal.timeout(2500),
    });
    if (response.status === 204) {
      clearReadings();
      status = "Chưa có dữ liệu mới từ iPhone.";
    } else if (response.ok) {
      renderReadings(new DataView(await response.arrayBuffer()));
      status = "Đang nhận dữ liệu từ iPhone.";
    } else {
      throw new Error("Bộ nhận trả về lỗi");
    }
  } catch (error) {
    clearReadings();
    status = "Mất kết nối với bộ nhận trên Mac.";
  }
  if (connectionStatus.textContent !== status) connectionStatus.textContent = status;
  setTimeout(refreshPhoneReadings, 500);
}

if (relayFromIPhone) {
  document.querySelector("#phone-relay").hidden = false;
  settingsSection.hidden = true;
  connectButton.textContent = connectLabel;
}

if (fromIPhone) {
  connectButton.hidden = true;
  settingsSection.hidden = true;
  document.querySelector("#phone-relay-link").hidden = false;
  connectionStatus.textContent = "Đang chờ dữ liệu từ iPhone…";
  refreshPhoneReadings();
} else if (!window.isSecureContext || !navigator.bluetooth) {
  connectButton.disabled = true;
  connectionStatus.textContent = relayFromIPhone
    ? "Mở trang HTTPS này trong Bluefy trên iPhone để kết nối Bluetooth."
    : "Mở trang trên Chrome có hỗ trợ Web Bluetooth qua localhost hoặc HTTPS.";
} else {
  connectButton.addEventListener("click", () => {
    if (device?.gatt.connected) {
      handleDisconnect();
    } else {
      connect();
    }
  });
}

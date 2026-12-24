import Combine
import CoreBluetooth
import Foundation

struct CaneDevice: Identifiable, Equatable {
    let id: UUID
    let name: String
    let rssi: Int?
    let remembered: Bool
}

final class RelayClient: NSObject, ObservableObject, CBCentralManagerDelegate, CBPeripheralDelegate {
    private var isRunning = false
    @Published private(set) var isRelaying = false
    @Published private(set) var bluetoothStatus = "Chưa kết nối"
    @Published private(set) var macStatus = "Chưa gửi dữ liệu"
    @Published private(set) var devices: [CaneDevice] = []
    @Published private(set) var selectedDeviceID: UUID?
    @Published private(set) var connectedDeviceID: UUID?
    @Published private(set) var reading: TelemetryReading?
    @Published private(set) var thresholds: AlarmThresholds?
    @Published private(set) var settingsStatus = "Kết nối ESP32-S3 để đọc ngưỡng."
    @Published private(set) var isSavingSettings = false

    private struct Discovery {
        let peripheral: CBPeripheral
        let name: String
        let rssi: Int
        let seenAt: Date
    }

    private struct RemoteCommand: Decodable {
        let id: String
        let deviceId: UUID
        let depthCm: UInt16
        let obstacleCm: UInt16
    }

    private let serviceID = CBUUID(string: "5373be34-d9fa-4974-b0fc-70564db1a5d4")
    private let telemetryID = CBUUID(string: "df2e911c-a4c4-4f93-8abd-a5a0a0f1bd63")
    private let settingsID = CBUUID(string: "a2fcb908-f39e-434b-9607-6d778b2d53e2")
    private lazy var central = CBCentralManager(delegate: self, queue: nil)
    private var nearby: [UUID: Discovery] = [:]
    private var rememberedNames = UserDefaults.standard.dictionary(forKey: "rememberedCaneDevices") as? [String: String] ?? [:]
    private var peripheral: CBPeripheral?
    private var settingsCharacteristic: CBCharacteristic?
    private var pendingThresholds: AlarmThresholds?
    private var verifyingAfterReconnect = false
    private var settingsTimeout: DispatchWorkItem?
    private var lastRemoteCommandID: String?
    private var pendingRemoteCommandID: String?
    private var failedRemoteCommandID: String?
    private var endpoint: URL?
    private var upload: URLSessionDataTask?
    private var uploadID: UUID?

    override init() {
        super.init()
        refreshDevices()
    }

    func start() {
        guard !isRunning else { return }
        isRunning = true
        let preferred = UserDefaults.standard.string(forKey: "preferredCaneDevice")
        if let preferred, rememberedNames[preferred] != nil {
            selectedDeviceID = UUID(uuidString: preferred)
        } else {
            selectedDeviceID = devices.first(where: { $0.remembered })?.id
        }
        updateBluetoothState(central.state)
    }

    func selectDevice(_ device: CaneDevice, remember: Bool) {
        if remember || device.remembered {
            rememberedNames[device.id.uuidString] = device.name
            UserDefaults.standard.set(rememberedNames, forKey: "rememberedCaneDevices")
            UserDefaults.standard.set(device.id.uuidString, forKey: "preferredCaneDevice")
        }
        if selectedDeviceID != device.id {
            disconnectCurrentDevice()
            selectedDeviceID = device.id
        }
        refreshDevices()
        updateBluetoothState(central.state)
        connectSelectedDevice()
    }

    func forgetDevice(_ device: CaneDevice) {
        rememberedNames.removeValue(forKey: device.id.uuidString)
        UserDefaults.standard.set(rememberedNames, forKey: "rememberedCaneDevices")
        if UserDefaults.standard.string(forKey: "preferredCaneDevice") == device.id.uuidString {
            UserDefaults.standard.removeObject(forKey: "preferredCaneDevice")
        }
        refreshDevices()
    }

    func disconnect() {
        selectedDeviceID = nil
        disconnectCurrentDevice()
        updateBluetoothState(central.state)
    }

    func refresh() {
        let now = Date()
        nearby = nearby.filter { entry in
            entry.key == peripheral?.identifier || now.timeIntervalSince(entry.value.seenAt) <= 10
        }
        refreshDevices()
        if let reading, now.timeIntervalSince(reading.receivedAt) > 3 {
            self.reading = nil
            if isRelaying { macStatus = "Đang chờ số đo mới từ ESP32-S3" }
        }
    }

    private func refreshDevices() {
        var rows = nearby.map { id, discovery in
            CaneDevice(id: id, name: discovery.name, rssi: discovery.rssi, remembered: rememberedNames[id.uuidString] != nil)
        }
        for (key, name) in rememberedNames {
            guard let id = UUID(uuidString: key), nearby[id] == nil else { continue }
            rows.append(CaneDevice(id: id, name: name, rssi: nil, remembered: true))
        }
        rows.sort { lhs, rhs in
            if lhs.remembered != rhs.remembered { return lhs.remembered }
            if (lhs.id == selectedDeviceID) != (rhs.id == selectedDeviceID) { return lhs.id == selectedDeviceID }
            return lhs.id.uuidString < rhs.id.uuidString
        }
        if devices != rows { devices = rows }
    }

    private func connectSelectedDevice() {
        guard isRunning, central.state == .poweredOn, peripheral == nil,
              let id = selectedDeviceID, let discovery = nearby[id] else { return }
        peripheral = discovery.peripheral
        bluetoothStatus = "Đang kết nối \(discovery.name)…"
        central.connect(discovery.peripheral)
    }

    private func disconnectCurrentDevice() {
        let previous = peripheral
        peripheral = nil
        previous?.delegate = nil
        if let previous { central.cancelPeripheralConnection(previous) }
        connectedDeviceID = nil
        cancelUpload()
        finishSettings("Kết nối ESP32-S3 để đọc ngưỡng.")
        lastRemoteCommandID = nil
        failedRemoteCommandID = nil
        clearDeviceReadings()
        if isRelaying { macStatus = "Đang chờ ESP32-S3" }
    }

    func saveThresholds(_ values: AlarmThresholds) {
        saveThresholds(values, remoteCommandID: nil)
    }

    private func saveThresholds(_ values: AlarmThresholds, remoteCommandID: String?) {
        guard let peripheral, let settingsCharacteristic, thresholds != nil, !isSavingSettings else { return }
        guard values.isValid else {
            settingsStatus = "Độ sâu từ 4–400 cm, vật cản từ 4–200 cm."
            return
        }
        pendingThresholds = values
        pendingRemoteCommandID = remoteCommandID
        isSavingSettings = true
        settingsStatus = "Đang lưu. Nếu cần ghép đôi, nhập mã BLE 482731."

        let timeout = DispatchWorkItem { [weak self] in
            self?.finishSettings("Chưa xác nhận được thao tác lưu. Hãy kết nối lại để kiểm tra ngưỡng.")
        }
        settingsTimeout = timeout
        DispatchQueue.main.asyncAfter(deadline: .now() + 60, execute: timeout)
        peripheral.writeValue(values.packet, for: settingsCharacteristic, type: .withResponse)
    }

    private func finishSettings(_ message: String, success: Bool = false) {
        settingsTimeout?.cancel()
        settingsTimeout = nil
        if !success, let pendingRemoteCommandID { failedRemoteCommandID = pendingRemoteCommandID }
        pendingRemoteCommandID = nil
        pendingThresholds = nil
        verifyingAfterReconnect = false
        isSavingSettings = false
        settingsStatus = message
    }

    private func clearDeviceReadings() {
        reading = nil
        settingsCharacteristic = nil
        thresholds = nil
        if pendingThresholds != nil {
            verifyingAfterReconnect = true
            settingsStatus = "Đang chờ ESP32-S3 kết nối lại để kiểm tra ngưỡng."
        } else {
            settingsStatus = "Kết nối ESP32-S3 để đọc ngưỡng."
        }
    }

    func startRelay(macAddress: String) {
        let address = macAddress.trimmingCharacters(in: .whitespacesAndNewlines)
        let normalizedAddress: String
        if address.lowercased().hasPrefix("https://") {
            normalizedAddress = address
        } else if address.contains("://") {
            macStatus = "Dán tên máy .ts.net từ Tailscale; không cần nhập giao thức."
            return
        } else {
            normalizedAddress = "https://\(address)"
        }
        guard let macURL = URL(string: normalizedAddress),
              macURL.scheme == "https", macURL.host?.hasSuffix(".ts.net") == true,
              macURL.user == nil, macURL.password == nil,
              macURL.query == nil, macURL.fragment == nil,
              macURL.path.isEmpty || macURL.path == "/" else {
            macStatus = "Dán tên máy .ts.net của Mac từ Tailscale."
            return
        }
        endpoint = macURL.appendingPathComponent("api").appendingPathComponent("telemetry")
        isRelaying = true
        macStatus = "Đang chờ gói đo từ ESP32-S3"
    }

    func stopRelay() {
        isRelaying = false
        endpoint = nil
        cancelUpload()
        macStatus = "Đã dừng chuyển tiếp"
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        if isRunning { updateBluetoothState(central.state) }
    }

    private func updateBluetoothState(_ state: CBManagerState) {
        if state != .poweredOn {
            peripheral?.delegate = nil
            peripheral = nil
            connectedDeviceID = nil
            nearby.removeAll()
            refreshDevices()
            cancelUpload()
            clearDeviceReadings()
            if isRelaying { macStatus = "Đang chờ Bluetooth" }
        }
        switch state {
        case .poweredOn:
            if !central.isScanning {
                central.scanForPeripherals(withServices: [serviceID], options: [CBCentralManagerScanOptionAllowDuplicatesKey: true])
            }
            if peripheral == nil {
                bluetoothStatus = selectedDeviceID == nil ? "Đang tìm thiết bị…" : "Đang chờ thiết bị đã chọn…"
            }
        case .poweredOff:
            bluetoothStatus = "Hãy bật Bluetooth trên iPhone"
        case .unauthorized:
            bluetoothStatus = "Cho phép app dùng Bluetooth trong Cài đặt iPhone"
        case .unsupported:
            bluetoothStatus = "Bluetooth LE không khả dụng"
        default:
            bluetoothStatus = "Đang chờ Bluetooth…"
        }
    }

    func centralManager(_ central: CBCentralManager, didDiscover peripheral: CBPeripheral,
                        advertisementData: [String: Any], rssi RSSI: NSNumber) {
        guard isRunning else { return }
        let name = advertisementData[CBAdvertisementDataLocalNameKey] as? String ?? peripheral.name ?? "ESP32-S3"
        nearby[peripheral.identifier] = Discovery(peripheral: peripheral, name: name, rssi: RSSI.intValue, seenAt: Date())
        refreshDevices()
        connectSelectedDevice()
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        guard isRunning, self.peripheral === peripheral else { return }
        peripheral.delegate = self
        peripheral.discoverServices([serviceID])
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
        reconnect(after: peripheral)
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral,
                        error: Error?) {
        reconnect(after: peripheral)
    }

    private func reconnect(after peripheral: CBPeripheral) {
        guard isRunning, self.peripheral === peripheral else { return }
        peripheral.delegate = nil
        self.peripheral = nil
        connectedDeviceID = nil
        nearby.removeValue(forKey: peripheral.identifier)
        refreshDevices()
        cancelUpload()
        clearDeviceReadings()
        if isRelaying { macStatus = "Đang chờ ESP32-S3 kết nối lại" }
        updateBluetoothState(central.state)
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        guard isRunning, self.peripheral === peripheral else { return }
        guard error == nil, let service = peripheral.services?.first(where: { $0.uuid == serviceID }) else {
            stopWithError("Không tìm thấy dịch vụ ESP32-S3")
            return
        }
        peripheral.discoverCharacteristics([telemetryID, settingsID], for: service)
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
        guard isRunning, self.peripheral === peripheral else { return }
        guard error == nil,
              let characteristic = service.characteristics?.first(where: { $0.uuid == telemetryID }),
              characteristic.properties.contains(.notify) else {
            stopWithError("ESP32-S3 chưa cung cấp luồng số đo BLE")
            return
        }
        peripheral.setNotifyValue(true, for: characteristic)
        if let settings = service.characteristics?.first(where: { $0.uuid == settingsID }),
           settings.properties.contains(.read), settings.properties.contains(.write) {
            settingsCharacteristic = settings
            settingsStatus = "Đang đọc ngưỡng từ ESP32-S3…"
            peripheral.readValue(for: settings)
        } else {
            finishSettings("Firmware hiện tại chưa hỗ trợ điều chỉnh ngưỡng.")
        }
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateNotificationStateFor characteristic: CBCharacteristic,
                    error: Error?) {
        guard isRunning, self.peripheral === peripheral, characteristic.uuid == telemetryID else { return }
        guard error == nil, characteristic.isNotifying else {
            stopWithError("Không đăng ký được luồng số đo BLE")
            return
        }
        connectedDeviceID = peripheral.identifier
        bluetoothStatus = "Đã kết nối ESP32-S3"
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor characteristic: CBCharacteristic, error: Error?) {
        guard isRunning, self.peripheral === peripheral else { return }
        if characteristic.uuid == settingsID {
            handleSettingsResponse(characteristic.value, error: error)
            return
        }
        guard characteristic.uuid == telemetryID, error == nil,
              let packet = characteristic.value, let reading = TelemetryReading(packet) else { return }
        self.reading = reading
        sendReading(packet, deviceID: peripheral.identifier)
    }

    private func sendReading(_ packet: Data, deviceID: UUID) {
        guard let endpoint, upload == nil else { return }
        var request = URLRequest(url: endpoint, timeoutInterval: 3)
        request.httpMethod = "POST"
        request.setValue("application/octet-stream", forHTTPHeaderField: "Content-Type")
        request.setValue(deviceID.uuidString, forHTTPHeaderField: "X-Cane-Device-ID")
        let reportedFailure = failedRemoteCommandID
        if let reportedFailure { request.setValue(reportedFailure, forHTTPHeaderField: "X-Cane-Command-Failed") }
        request.httpBody = packet

        let id = UUID()
        uploadID = id
        upload = URLSession.shared.dataTask(with: request) { [weak self] data, response, error in
            let status = (response as? HTTPURLResponse)?.statusCode
            DispatchQueue.main.async { [weak self] in
                guard let self, self.uploadID == id, self.selectedDeviceID == deviceID else { return }
                self.upload = nil
                self.uploadID = nil
                if status == 204 || status == 200 {
                    self.macStatus = "Mac đang nhận dữ liệu"
                    if self.failedRemoteCommandID == reportedFailure { self.failedRemoteCommandID = nil }
                    if status == 200, let data,
                       let command = try? JSONDecoder().decode(RemoteCommand.self, from: data) {
                        self.applyRemoteCommand(command)
                    }
                } else if status == 401 || status == 403 {
                    self.macStatus = "Kiểm tra hai máy đang dùng cùng tài khoản Tailscale."
                } else if status == 503 {
                    self.macStatus = "MacBook chưa nhận diện được tài khoản Tailscale."
                } else if let status {
                    self.macStatus = "Bộ nhận trên Mac trả lỗi HTTP \(status)"
                } else if error != nil {
                    self.macStatus = "Không tới được Mac. Kiểm tra Tailscale và bộ nhận."
                }
            }
        }
        upload?.resume()
    }

    private func applyRemoteCommand(_ command: RemoteCommand) {
        guard command.deviceId == selectedDeviceID, command.deviceId == connectedDeviceID,
              command.id != lastRemoteCommandID, !isSavingSettings,
              settingsCharacteristic != nil, thresholds != nil else { return }
        let values = AlarmThresholds(depthCm: command.depthCm, obstacleCm: command.obstacleCm)
        guard values.isValid else { return }
        lastRemoteCommandID = command.id
        saveThresholds(values, remoteCommandID: command.id)
    }

    func peripheral(_ peripheral: CBPeripheral, didWriteValueFor characteristic: CBCharacteristic, error: Error?) {
        guard isRunning, self.peripheral === peripheral, characteristic.uuid == settingsID,
              pendingThresholds != nil else { return }
        guard error == nil else {
            finishSettings("Không ghi được ngưỡng. Kiểm tra ghép đôi Bluetooth rồi thử lại.")
            return
        }
        peripheral.readValue(for: characteristic)
    }

    private func handleSettingsResponse(_ data: Data?, error: Error?) {
        guard error == nil, let data else {
            if pendingThresholds != nil {
                settingsStatus = "Chưa đọc được xác nhận. Đang chờ ESP32-S3 kết nối lại…"
            } else {
                finishSettings("Không đọc được ngưỡng từ ESP32-S3.")
            }
            return
        }
        let bytes = [UInt8](data)
        guard bytes.count == 5 else {
            finishSettings("Cần cập nhật firmware để điều chỉnh hai ngưỡng cảnh báo.")
            return
        }
        let values = AlarmThresholds(depthCm: TelemetryReading.u16(bytes, at: 1), obstacleCm: TelemetryReading.u16(bytes, at: 3))
        guard values.isValid else {
            finishSettings("Firmware trả về ngưỡng không hợp lệ.")
            return
        }
        guard let pendingThresholds else {
            thresholds = values
            settingsStatus = "Đã đọc ngưỡng đang dùng."
            return
        }
        if verifyingAfterReconnect {
            thresholds = values
            finishSettings(values == pendingThresholds ? "Đã áp dụng hai ngưỡng." : "Ngưỡng sau khi kết nối lại khác giá trị đã gửi.", success: values == pendingThresholds)
            return
        }
        switch bytes[0] {
        case 1 where values == pendingThresholds:
            settingsStatus = "Đã lưu. ESP32-S3 đang khởi động lại…"
        case 2:
            finishSettings("ESP32-S3 từ chối ngưỡng không hợp lệ.")
        case 3:
            finishSettings("ESP32-S3 không lưu được ngưỡng vào bộ nhớ.")
        default:
            finishSettings("ESP32-S3 chưa xác nhận thao tác lưu.")
        }
    }

    private func cancelUpload() {
        uploadID = nil
        upload?.cancel()
        upload = nil
    }

    private func stopWithError(_ message: String) {
        disconnect()
        bluetoothStatus = message
    }
}

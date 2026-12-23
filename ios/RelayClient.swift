import Combine
import CoreBluetooth
import Foundation

final class RelayClient: NSObject, ObservableObject, CBCentralManagerDelegate, CBPeripheralDelegate {
    @Published private(set) var isRunning = false
    @Published private(set) var isRelaying = false
    @Published private(set) var bluetoothStatus = "Chưa kết nối"
    @Published private(set) var macStatus = "Chưa gửi dữ liệu"

    private let serviceID = CBUUID(string: "5373be34-d9fa-4974-b0fc-70564db1a5d4")
    private let telemetryID = CBUUID(string: "df2e911c-a4c4-4f93-8abd-a5a0a0f1bd63")
    private lazy var central = CBCentralManager(delegate: self, queue: nil)
    private var peripheral: CBPeripheral?
    private var endpoint: URL?
    private var token = ""
    private var upload: URLSessionDataTask?
    private var uploadID: UUID?

    func start() {
        isRunning = true
        updateBluetoothState(central.state)
    }

    func startRelay(macAddress: String, relayToken: String) {
        let address = macAddress.trimmingCharacters(in: .whitespacesAndNewlines)
        guard let macURL = URL(string: address),
              macURL.scheme == "https", macURL.host?.hasSuffix(".ts.net") == true,
              macURL.user == nil, macURL.password == nil,
              macURL.query == nil, macURL.fragment == nil,
              macURL.path.isEmpty || macURL.path == "/" else {
            macStatus = "Nhập địa chỉ HTTPS .ts.net của Mac do Tailscale Serve hiển thị."
            return
        }

        let code = relayToken.trimmingCharacters(in: .whitespacesAndNewlines)
        guard code.range(of: "^[A-Za-z0-9_-]{32}$", options: .regularExpression) != nil else {
            macStatus = "Nhập mã gửi dữ liệu 32 ký tự từ Terminal trên Mac."
            return
        }

        endpoint = macURL.appendingPathComponent("api").appendingPathComponent("telemetry")
        token = code
        isRelaying = true
        macStatus = "Đang chờ gói đo từ ESP32-S3"
    }

    func stopRelay() {
        isRelaying = false
        endpoint = nil
        token = ""
        cancelUpload()
        macStatus = "Đã dừng chuyển tiếp"
    }

    func stop() {
        isRunning = false
        if isRelaying { stopRelay() }
        central.stopScan()
        if let peripheral {
            peripheral.delegate = nil
            central.cancelPeripheralConnection(peripheral)
            self.peripheral = nil
        }
        bluetoothStatus = "Chưa kết nối"
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        if isRunning { updateBluetoothState(central.state) }
    }

    private func updateBluetoothState(_ state: CBManagerState) {
        if state != .poweredOn {
            peripheral?.delegate = nil
            peripheral = nil
            cancelUpload()
            if isRelaying { macStatus = "Đang chờ Bluetooth" }
        }

        switch state {
        case .poweredOn:
            if peripheral == nil {
                bluetoothStatus = "Đang tìm ESP32-S3…"
                central.scanForPeripherals(withServices: [serviceID])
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
        guard isRunning, self.peripheral == nil else { return }
        self.peripheral = peripheral
        central.stopScan()
        bluetoothStatus = "Đang kết nối ESP32-S3…"
        central.connect(peripheral)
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
        cancelUpload()
        if isRelaying { macStatus = "Đang chờ ESP32-S3 kết nối lại" }
        updateBluetoothState(central.state)
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        guard isRunning, self.peripheral === peripheral else { return }
        guard error == nil, let service = peripheral.services?.first(where: { $0.uuid == serviceID }) else {
            stopWithError("Không tìm thấy dịch vụ đo khoảng cách")
            return
        }
        peripheral.discoverCharacteristics([telemetryID], for: service)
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
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateNotificationStateFor characteristic: CBCharacteristic,
                    error: Error?) {
        guard isRunning, self.peripheral === peripheral, characteristic.uuid == telemetryID else { return }
        guard error == nil, characteristic.isNotifying else {
            stopWithError("Không đăng ký được luồng số đo BLE")
            return
        }
        bluetoothStatus = "Đã kết nối ESP32-S3"
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor characteristic: CBCharacteristic, error: Error?) {
        guard isRunning, self.peripheral === peripheral, characteristic.uuid == telemetryID,
              error == nil, let packet = characteristic.value, packet.count == 5,
              let endpoint, upload == nil else { return }

        var request = URLRequest(url: endpoint, timeoutInterval: 3)
        request.httpMethod = "POST"
        request.setValue("Bearer " + token, forHTTPHeaderField: "Authorization")
        request.setValue("application/octet-stream", forHTTPHeaderField: "Content-Type")
        request.httpBody = packet

        // Skip intermediate readings while a request is in flight.
        let id = UUID()
        uploadID = id
        upload = URLSession.shared.dataTask(with: request) { [weak self] _, response, error in
            let status = (response as? HTTPURLResponse)?.statusCode
            DispatchQueue.main.async { [weak self] in
                guard let self, self.uploadID == id else { return }
                self.upload = nil
                self.uploadID = nil
                if status == 204 {
                    self.macStatus = "Mac đang nhận dữ liệu"
                } else if status == 401 {
                    self.macStatus = "Mã gửi dữ liệu không đúng. Lấy mã của phiên hiện tại trên Mac."
                } else if let status {
                    self.macStatus = "Bộ nhận trên Mac trả lỗi HTTP \(status)"
                } else if error != nil {
                    self.macStatus = "Không tới được Mac. Kiểm tra Tailscale và bộ nhận."
                }
            }
        }
        upload?.resume()
    }

    private func cancelUpload() {
        uploadID = nil
        upload?.cancel()
        upload = nil
    }

    private func stopWithError(_ message: String) {
        stop()
        bluetoothStatus = message
    }
}

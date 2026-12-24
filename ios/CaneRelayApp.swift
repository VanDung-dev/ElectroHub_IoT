import SwiftUI
import UIKit
import Combine

@main
struct CaneRelayApp: App {
    var body: some Scene {
        WindowGroup {
            RelayView()
        }
    }
}

struct RelayView: View {
    @StateObject private var relay = RelayClient()
    private let timer = Timer.publish(every: 1, on: .main, in: .common).autoconnect()

    var body: some View {
        TabView {
            ConnectionPage(relay: relay)
                .tabItem { Label("Kết nối", systemImage: "antenna.radiowaves.left.and.right") }
            InformationPage(reading: relay.reading)
                .tabItem { Label("Thông tin", systemImage: "info.circle") }
            ConfigurationPage(relay: relay)
                .tabItem { Label("Cấu hình", systemImage: "gearshape") }
        }
        .onAppear { relay.start() }
        .onReceive(timer) { _ in relay.refresh() }
        .onChange(of: relay.connectedDeviceID) { deviceID in
            UIApplication.shared.isIdleTimerDisabled = deviceID != nil
        }
    }
}

private struct ConnectionPage: View {
    @ObservedObject var relay: RelayClient
    @AppStorage("macAddress") private var macAddress = ""
    @AppStorage("rememberCaneOnConnect") private var rememberOnConnect = true

    var body: some View {
        NavigationStack {
            Form {
                Section("Bluetooth") {
                    LabeledContent("Trạng thái", value: relay.bluetoothStatus)
                    Toggle("Ghi nhớ khi kết nối", isOn: $rememberOnConnect)
                    if relay.selectedDeviceID != nil {
                        Button("Ngắt kết nối ESP32-S3") { relay.disconnect() }
                    }
                }

                Section("Thiết bị đã nhớ") {
                    let remembered = relay.devices.filter(\.remembered)
                    if remembered.isEmpty {
                        Text("Chưa ghi nhớ thiết bị nào.").foregroundStyle(.secondary)
                    }
                    ForEach(remembered) { device in
                        deviceRow(device)
                            .swipeActions {
                                Button("Quên", role: .destructive) { relay.forgetDevice(device) }
                            }
                    }
                }

                Section("Thiết bị chưa nhớ ở gần") {
                    let discovered = relay.devices.filter { !$0.remembered }
                    if discovered.isEmpty {
                        Text("Đang tìm ESP32-S3…").foregroundStyle(.secondary)
                    }
                    ForEach(discovered) { device in
                        deviceRow(device)
                    }
                }

                Section {
                    TextField("Dán tên Mac từ Tailscale", text: $macAddress)
                        .keyboardType(.URL)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                        .disabled(relay.isRelaying)
                    LabeledContent("Trạng thái", value: relay.macStatus)
                    Button(relay.isRelaying ? "Dừng gửi dữ liệu" : "Gửi dữ liệu về MacBook") {
                        if relay.isRelaying {
                            relay.stopRelay()
                        } else {
                            relay.startRelay(macAddress: macAddress)
                        }
                    }
                    .disabled(!relay.isRelaying && relay.selectedDeviceID == nil)
                } header: {
                    Text("MacBook · Tailscale")
                } footer: {
                    Text("Dán tên máy .ts.net từ Tailscale; app tự thêm HTTPS. iPhone và MacBook cần dùng cùng tài khoản Tailscale.")
                }
            }
            .navigationTitle("Kết nối")
        }
    }

    private func deviceRow(_ device: CaneDevice) -> some View {
        Button {
            relay.selectDevice(device, remember: rememberOnConnect)
        } label: {
            HStack {
                VStack(alignment: .leading) {
                    Text(device.name).foregroundStyle(.primary)
                    Text(device.id.uuidString).font(.caption2).foregroundStyle(.secondary)
                }
                Spacer()
                VStack(alignment: .trailing) {
                    if relay.connectedDeviceID == device.id {
                        Text("Đã kết nối")
                    } else if relay.selectedDeviceID == device.id {
                        Text("Đã chọn")
                    }
                    if let rssi = device.rssi, relay.connectedDeviceID != device.id {
                        Text("\(rssi) dBm").font(.caption).foregroundStyle(.secondary)
                    } else if device.rssi == nil {
                        Text("Ngoài tầm").font(.caption).foregroundStyle(.secondary)
                    }
                }
            }
        }
    }
}

private struct InformationPage: View {
    let reading: TelemetryReading?

    var body: some View {
        NavigationStack {
            Form {
                if let reading {
                    Section("Độ sâu · VL53L1X") {
                        LabeledContent("Khoảng cách đo", value: distance(reading.tofValid ? reading.depthCm : nil))
                        LabeledContent("Ngưỡng rung", value: threshold(reading.thresholds?.depthCm))
                        LabeledContent("Trạng thái cảm biến", value: reading.tofStatus)
                        LabeledContent("Cảnh báo rung", value: alertStatus(reading.depthAlert, enabled: reading.systemEnabled))
                    }
                    Section("Vật cản · HY-SR04") {
                        LabeledContent("Khoảng cách", value: distance(reading.obstacleCm, valid: reading.ultrasonicValid))
                        LabeledContent("Ngưỡng còi", value: threshold(reading.thresholds?.obstacleCm))
                        LabeledContent("Trạng thái cảm biến", value: reading.ultrasonicValid.map { $0 ? "Đang đo" : "Không có vật cản hợp lệ" } ?? "—")
                        LabeledContent("Cảnh báo loa", value: alertStatus(reading.obstacleAlert, enabled: reading.systemEnabled))
                    }
                    Section("Thiết bị") {
                        LabeledContent("Hệ thống", value: reading.systemEnabled ? "Bật" : "Tạm dừng")
                        LabeledContent("Motor", value: outputStatus(reading.motorReady))
                        LabeledContent("Loa", value: outputStatus(reading.buzzerReady))
                        LabeledContent("TFT", value: outputStatus(reading.tftReady))
                        LabeledContent("Pin", value: reading.batteryPercent.map { "\($0)%" } ?? "Chưa có dữ liệu")
                    }
                } else {
                    Section("Thông số hiện tại") {
                        Text("Chưa có số đo mới từ ESP32-S3.").foregroundStyle(.secondary)
                    }
                }
            }
            .navigationTitle("Thông tin")
        }
    }

    private func distance(_ cm: Double?, valid: Bool? = nil) -> String {
        guard let cm else { return "—" }
        let value = cm.formatted(.number.precision(.fractionLength(1))) + " cm"
        return valid == false ? value + " (mẫu cũ)" : value
    }

    private func threshold(_ cm: UInt16?) -> String {
        cm.map { "\($0) cm" } ?? "Firmware cũ"
    }

    private func outputStatus(_ ready: Bool?) -> String {
        guard let ready else { return "—" }
        return ready ? "Sẵn sàng" : "Lỗi khởi tạo"
    }

    private func alertStatus(_ active: Bool?, enabled: Bool) -> String {
        guard enabled else { return "Tạm dừng" }
        guard let active else { return "Firmware cũ" }
        return active ? "Đang cảnh báo" : "Yên lặng"
    }
}

private struct ConfigurationPage: View {
    @ObservedObject var relay: RelayClient
    @State private var depth = ""
    @State private var obstacle = ""
    @State private var validationMessage = ""

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    LabeledContent("Độ sâu gây rung (cm)") {
                        TextField("—", text: $depth)
                            .keyboardType(.numberPad)
                            .multilineTextAlignment(.trailing)
                    }
                    LabeledContent("Vật cản gây kêu (cm)") {
                        TextField("—", text: $obstacle)
                            .keyboardType(.numberPad)
                            .multilineTextAlignment(.trailing)
                    }
                    Button("Lưu cấu hình") {
                        guard let depth = UInt16(depth), let obstacle = UInt16(obstacle) else {
                            validationMessage = "Nhập hai khoảng cách bằng số nguyên."
                            return
                        }
                        let values = AlarmThresholds(depthCm: depth, obstacleCm: obstacle)
                        guard values.isValid else {
                            validationMessage = "Độ sâu từ 4–400 cm, vật cản từ 4–200 cm."
                            return
                        }
                        validationMessage = ""
                        relay.saveThresholds(values)
                    }
                } header: {
                    Text("Ngưỡng cảnh báo")
                } footer: {
                    Text(validationMessage.isEmpty ? relay.settingsStatus : validationMessage)
                }
                .disabled(relay.thresholds == nil || relay.isSavingSettings)
            }
            .navigationTitle("Cấu hình")
            .onAppear { showThresholds(relay.thresholds) }
            .onChange(of: relay.thresholds) { showThresholds($0) }
        }
    }

    private func showThresholds(_ values: AlarmThresholds?) {
        depth = values.map { String($0.depthCm) } ?? ""
        obstacle = values.map { String($0.obstacleCm) } ?? ""
        validationMessage = ""
    }
}

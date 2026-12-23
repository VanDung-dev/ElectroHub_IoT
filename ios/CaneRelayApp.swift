import SwiftUI
import UIKit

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
    @AppStorage("macAddress") private var macAddress = ""
    @State private var relayToken = ""

    var body: some View {
        NavigationStack {
            Form {
                Section("ESP32-S3 · Bluetooth") {
                    LabeledContent("Trạng thái", value: relay.bluetoothStatus)
                    Button(relay.isRunning ? "Ngắt kết nối" : "Kết nối ESP32-S3") {
                        if relay.isRunning {
                            relay.stop()
                        } else {
                            relay.start()
                        }
                    }
                }

                Section {
                    TextField("Địa chỉ HTTPS của Mac", text: $macAddress)
                        .keyboardType(.URL)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                        .disabled(relay.isRelaying)
                    SecureField("Mã gửi dữ liệu", text: $relayToken)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                        .disabled(relay.isRelaying)
                    LabeledContent("Trạng thái", value: relay.macStatus)
                    Button(relay.isRelaying ? "Dừng gửi dữ liệu" : "Gửi dữ liệu về MacBook") {
                        if relay.isRelaying {
                            relay.stopRelay()
                        } else {
                            relay.startRelay(macAddress: macAddress, relayToken: relayToken)
                        }
                    }
                    .disabled(!relay.isRunning)
                } header: {
                    Text("MacBook · Tailscale")
                } footer: {
                    Text("Bật Tailscale trên cả hai máy, nhập địa chỉ và mã phiên từ MacBook. Giữ app mở khi chuyển tiếp.")
                }
            }
            .navigationTitle("CaneRelay")
        }
        .onChange(of: relay.isRunning) { running in
            UIApplication.shared.isIdleTimerDisabled = running
        }
    }
}

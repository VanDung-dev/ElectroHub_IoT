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
                Section("Mac trên Tailscale") {
                    TextField("Địa chỉ HTTPS của Mac", text: $macAddress)
                        .keyboardType(.URL)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                    SecureField("Mã gửi dữ liệu", text: $relayToken)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                }
                .disabled(relay.isRunning)

                Section("Kết nối") {
                    LabeledContent("ESP32-S3", value: relay.bluetoothStatus)
                    LabeledContent("Mac", value: relay.macStatus)
                }

                Section {
                    Button(relay.isRunning ? "Dừng chuyển tiếp" : "Bắt đầu chuyển tiếp") {
                        if relay.isRunning {
                            relay.stop()
                        } else {
                            relay.start(macAddress: macAddress, relayToken: relayToken)
                        }
                    }
                } footer: {
                    Text("Giữ app mở và iPhone trong tầm Bluetooth của gậy khi chuyển tiếp.")
                }
            }
            .navigationTitle("Chuyển tiếp số đo")
        }
        .onChange(of: relay.isRunning) { running in
            UIApplication.shared.isIdleTimerDisabled = running
        }
    }
}

import Foundation

struct AlarmThresholds: Equatable {
    let depthCm: UInt16
    let obstacleCm: UInt16

    var isValid: Bool {
        (4...400).contains(depthCm) && (4...200).contains(obstacleCm)
    }

    var packet: Data {
        Data([UInt8(depthCm & 0xff), UInt8(depthCm >> 8),
              UInt8(obstacleCm & 0xff), UInt8(obstacleCm >> 8)])
    }
}

struct TelemetryReading {
    let obstacleCm: Double?
    let tofCm: Double?
    private let groundCm: Double?
    let thresholds: AlarmThresholds?
    let batteryPercent: UInt8?
    private let flags: UInt8
    private let sensorFlags: UInt8?
    private let alarmFlags: UInt8?
    let receivedAt = Date()

    init?(_ packet: Data) {
        let bytes = [UInt8](packet)
        let isVersion2 = bytes.count == 12 && bytes[5] == 2 && bytes[10] <= 5
        let isVersion3 = bytes.count == 16 && bytes[5] == 3 && bytes[10] <= 3
        let isVersion4 = bytes.count == 17 && bytes[5] == 4 && bytes[10] <= 3 &&
            (bytes[16] <= 100 || bytes[16] == 255)
        guard bytes.count == 5 || isVersion2 || isVersion3 || isVersion4 else { return nil }
        guard bytes[3] <= 3 || bytes[3] == 255 else { return nil }

        obstacleCm = Self.distance(bytes, at: 0)
        flags = bytes[2]
        tofCm = isVersion2 || isVersion3 || isVersion4 ? Self.distance(bytes, at: 6) : nil
        groundCm = isVersion2 || isVersion3 || isVersion4 ? Self.distance(bytes, at: 8) : nil
        alarmFlags = isVersion3 || isVersion4 ? bytes[10] : nil
        sensorFlags = isVersion2 || isVersion3 || isVersion4 ? bytes[11] : nil
        batteryPercent = isVersion4 && bytes[16] <= 100 ? bytes[16] : nil
        if isVersion3 || isVersion4 {
            let values = AlarmThresholds(depthCm: Self.u16(bytes, at: 12), obstacleCm: Self.u16(bytes, at: 14))
            guard values.isValid else { return nil }
            thresholds = values
        } else {
            thresholds = nil
        }
    }

    var depthCm: Double? {
        guard let tofCm, let groundCm else { return nil }
        return tofCm - groundCm
    }

    var systemEnabled: Bool { flags & 0x01 != 0 }
    var motorReady: Bool { flags & 0x04 != 0 }
    var buzzerReady: Bool { flags & 0x08 != 0 }
    var buttonChecked: Bool { flags & 0x10 != 0 }
    var depthAlert: Bool? { alarmFlags.map { $0 & 0x01 != 0 } }
    var obstacleAlert: Bool? { alarmFlags.map { $0 & 0x02 != 0 } }
    var ultrasonicValid: Bool? { sensorFlags.map { $0 & 0x08 != 0 } }
    var tftReady: Bool? { sensorFlags.map { $0 & 0x10 != 0 } }

    var tofStatus: String {
        guard let sensorFlags else { return "Firmware cũ" }
        if sensorFlags & 0x01 == 0 { return "Lỗi khởi tạo" }
        if sensorFlags & 0x02 == 0 { return "Chưa có dữ liệu mới" }
        if sensorFlags & 0x04 == 0 { return "Mẫu đo không hợp lệ" }
        return "Đang đo"
    }

    var tofValid: Bool { sensorFlags.map { $0 & 0x07 == 0x07 } ?? false }

    private static func distance(_ bytes: [UInt8], at index: Int) -> Double? {
        let millimeters = u16(bytes, at: index)
        return millimeters == .max ? nil : Double(millimeters) / 10
    }

    static func u16(_ bytes: [UInt8], at index: Int) -> UInt16 {
        UInt16(bytes[index]) | (UInt16(bytes[index + 1]) << 8)
    }
}

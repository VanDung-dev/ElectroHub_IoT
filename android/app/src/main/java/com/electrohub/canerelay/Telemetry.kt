package com.electrohub.canerelay

import java.nio.ByteBuffer
import java.nio.ByteOrder

internal data class Thresholds(val depth: Int, val obstacle: Int) {
    val valid get() = depth in 4..400 && obstacle in 4..200

    fun encode(): ByteArray = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN)
        .putShort(depth.toShort()).putShort(obstacle.toShort()).array()

    companion object {
        fun decode(bytes: ByteArray, offset: Int): Thresholds? {
            if (bytes.size < offset + 4) return null
            return Thresholds(bytes.u16(offset), bytes.u16(offset + 2)).takeIf { it.valid }
        }
    }
}

private fun ByteArray.u8(index: Int) = this[index].toInt() and 255
private fun ByteArray.u16(index: Int) = u8(index) or (u8(index + 1) shl 8)
private fun ByteArray.distance(index: Int) = u16(index).takeUnless { it == 65535 }?.div(10.0)

internal data class Telemetry(
    val depth: Double?,
    val obstacle: Double?,
    val thresholds: Thresholds?,
    val battery: Int?,
    val enabled: Boolean,
    val motorReady: Boolean,
    val buzzerReady: Boolean,
    val tftReady: Boolean?,
    val obstacleValid: Boolean?,
    val depthAlert: Boolean?,
    val obstacleAlert: Boolean?,
    val tofStatus: String
)

internal fun decodeTelemetry(bytes: ByteArray): Telemetry? {
    val version = when (bytes.size) {
        5 -> 1
        12 -> 2
        16 -> 3
        17 -> 4
        else -> return null
    }
    if (bytes.u8(3) !in 0..3 && bytes.u8(3) != 255) return null
    if (version > 1 && bytes.u8(5) != version) return null
    if (version == 2 && bytes.u8(10) > 5) return null
    if (version >= 3 && bytes.u8(10) > 3) return null
    val battery = if (version == 4) bytes.u8(16).takeUnless { it == 255 } else null
    if (battery != null && battery > 100) return null
    val thresholds = if (version >= 3) Thresholds.decode(bytes, 12) ?: return null else null
    val sensors = if (version >= 2) bytes.u8(11) else null
    val depth = if (sensors != null && sensors and 7 == 7) {
        val tof = bytes.distance(6)
        val ground = bytes.distance(8)
        if (tof != null && ground != null) tof - ground else null
    } else null
    val alarms = if (version >= 3) bytes.u8(10) else null
    val flags = bytes.u8(2)
    val tofStatus = when {
        sensors == null -> "Firmware cũ"
        sensors and 1 == 0 -> "Lỗi khởi tạo"
        sensors and 2 == 0 -> "Chưa có dữ liệu mới"
        sensors and 4 == 0 -> "Mẫu đo không hợp lệ"
        else -> "Đang đo"
    }
    return Telemetry(
        depth = depth,
        obstacle = bytes.distance(0),
        thresholds = thresholds,
        battery = battery,
        enabled = flags and 1 != 0,
        motorReady = flags and 4 != 0,
        buzzerReady = flags and 8 != 0,
        tftReady = sensors?.let { it and 16 != 0 },
        obstacleValid = sensors?.let { it and 8 != 0 },
        depthAlert = alarms?.let { it and 1 != 0 },
        obstacleAlert = alarms?.let { it and 2 != 0 },
        tofStatus = tofStatus
    )
}

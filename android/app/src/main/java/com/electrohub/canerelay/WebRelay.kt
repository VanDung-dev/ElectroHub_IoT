package com.electrohub.canerelay

import android.os.Handler
import android.util.Log
import org.json.JSONException
import org.json.JSONObject
import java.io.IOException
import java.net.URL
import java.util.UUID
import java.util.concurrent.Executors
import javax.net.ssl.HttpsURLConnection

internal data class Command(val id: String, val thresholds: Thresholds)

internal class WebRelay(private val main: Handler) {
    private val worker = Executors.newSingleThreadExecutor()
    private val endpoint = URL(BuildConfig.TELEMETRY_URL)
    private var busy = false

    fun send(address: String, packet: ByteArray, failed: String?, onCommand: (Command) -> Unit) {
        if (busy) return
        busy = true
        val deviceId = UUID.nameUUIDFromBytes(address.toByteArray()).toString()
        worker.execute {
            val command = try {
                upload(deviceId, packet, failed)
            } catch (error: IOException) {
                Log.w("CaneRelay", "Không gửi được số đo: ${error.javaClass.simpleName}")
                null
            } catch (error: JSONException) {
                Log.w("CaneRelay", "Phản hồi cấu hình không hợp lệ")
                null
            }
            main.post {
                busy = false
                if (command != null) onCommand(command)
            }
        }
    }

    private fun upload(deviceId: String, packet: ByteArray, failed: String?): Command? {
        val connection = endpoint.openConnection() as HttpsURLConnection
        try {
            connection.requestMethod = "POST"
            connection.connectTimeout = 3000
            connection.readTimeout = 3000
            connection.instanceFollowRedirects = false
            connection.doOutput = true
            connection.setFixedLengthStreamingMode(packet.size)
            connection.setRequestProperty("Content-Type", "application/octet-stream")
            connection.setRequestProperty("X-Cane-Device-ID", deviceId)
            connection.setRequestProperty("X-Cane-Platform", "android")
            if (failed != null) connection.setRequestProperty("X-Cane-Command-Failed", failed)
            connection.outputStream.use { it.write(packet) }
            if (connection.responseCode != 200) return null
            val response = connection.inputStream.bufferedReader().use { JSONObject(it.readText()) }
            if (response.getString("deviceId") != deviceId) return null
            val values = Thresholds(response.getInt("depthCm"), response.getInt("obstacleCm"))
            val id = response.getString("id")
            return if (values.valid && id.isNotBlank()) Command(id, values) else null
        } finally {
            connection.disconnect()
        }
    }

    fun close() {
        worker.shutdownNow()
    }
}

package com.electrohub.canerelay

import android.annotation.SuppressLint
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ServiceInfo
import android.os.Binder
import android.os.Build
import android.os.Handler
import android.os.Looper
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import java.util.UUID

private val SERVICE = UUID.fromString("5373be34-d9fa-4974-b0fc-70564db1a5d4")
private val TELEMETRY = UUID.fromString("df2e911c-a4c4-4f93-8abd-a5a0a0f1bd63")
private val SETTINGS = UUID.fromString("a2fcb908-f39e-434b-9607-6d778b2d53e2")
private val CCCD = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
private const val CHANNEL = "cane_connection"
private const val PREFERRED = "preferred"

@SuppressLint("MissingPermission")
internal class RelayService : Service() {
    inner class LocalBinder : Binder() {
        val service get() = this@RelayService
    }

    private val main = Handler(Looper.getMainLooper())
    private val web = WebRelay(main)
    private val bluetooth by lazy { getSystemService(BluetoothManager::class.java) }
    private val adapter get() = bluetooth.adapter
    private val preferences by lazy { getSharedPreferences("devices", MODE_PRIVATE) }
    private var gatt: BluetoothGatt? = null
    private var settings: BluetoothGattCharacteristic? = null
    private var autoConnect = true
    private var awaitingBond = false
    private var rememberSelection = false
    private var connectedDevice: String? = null
    private var pending: Thresholds? = null
    private var verifying = false
    private var commandId: String? = null
    private var failedId: String? = null
    private var lastCommand: String? = null
    private val expireReading = Runnable { reading = null }
    private val saveTimeout = Runnable { finishSave("Chưa xác nhận được thao tác lưu.") }
    private val reconnect = Runnable { connect() }

    var systemDevices by mutableStateOf(emptyList<String>())
        private set
    var remembered by mutableStateOf(emptySet<String>())
        private set
    var selected by mutableStateOf<String?>(null)
        private set
    var bluetoothEnabled by mutableStateOf(false)
        private set
    var status by mutableStateOf("Chưa kết nối")
        private set
    var reading by mutableStateOf<Telemetry?>(null)
        private set
    var thresholds by mutableStateOf<Thresholds?>(null)
        private set
    var saving by mutableStateOf(false)
        private set
    var settingsStatus by mutableStateOf("Kết nối ESP32-S3 để đọc ngưỡng.")
        private set

    private val bluetoothState = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (awaitingBond && intent.action == BluetoothDevice.ACTION_BOND_STATE_CHANGED) {
                val state = intent.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, BluetoothDevice.ERROR)
                val device = if (Build.VERSION.SDK_INT >= 33) {
                    intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE, BluetoothDevice::class.java)
                } else {
                    @Suppress("DEPRECATION")
                    intent.getParcelableExtra<BluetoothDevice>(BluetoothDevice.EXTRA_DEVICE)
                }
                if (device?.address == selected && state == BluetoothDevice.BOND_NONE) {
                    disconnect()
                    status = "Android chưa ghép đôi được với ESP32-S3."
                    return
                }
            }
            refreshBluetooth()
        }
    }

    fun refreshBluetooth() {
        bluetoothEnabled = adapter.isEnabled
        if (!bluetoothEnabled) {
            connectedDevice = null
            systemDevices = emptyList()
            closeLink()
            status = "Hãy bật Bluetooth"
            return
        }
        val connected = bluetooth.getConnectedDevices(BluetoothProfile.GATT).filter(::isCane).map { it.address }
        val paired = adapter.bondedDevices.filter(::isCane).map { it.address }
        connectedDevice = connected.singleOrNull()
        systemDevices = (connected + paired).distinct()
        connect()
    }

    private fun isCane(device: BluetoothDevice): Boolean =
        device.address in remembered || device.name?.startsWith("ESP32", ignoreCase = true) == true

    override fun onCreate() {
        super.onCreate()
        remembered = preferences.getStringSet("remembered", emptySet()).orEmpty().toSet()
        val filter = IntentFilter(BluetoothAdapter.ACTION_STATE_CHANGED).apply {
            addAction(BluetoothDevice.ACTION_ACL_CONNECTED)
            addAction(BluetoothDevice.ACTION_ACL_DISCONNECTED)
            addAction(BluetoothDevice.ACTION_BOND_STATE_CHANGED)
        }
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(bluetoothState, filter, RECEIVER_EXPORTED)
        else registerReceiver(bluetoothState, filter)
        getSystemService(NotificationManager::class.java).createNotificationChannel(
            NotificationChannel(CHANNEL, "Kết nối ESP32-S3", NotificationManager.IMPORTANCE_LOW)
        )
    }

    override fun onBind(intent: Intent): Binder {
        refreshBluetooth()
        return LocalBinder()
    }

    override fun onRebind(intent: Intent) {
        refreshBluetooth()
    }

    override fun onUnbind(intent: Intent) = true

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val address = intent?.getStringExtra("address")
        if (address == null || !BluetoothAdapter.checkBluetoothAddress(address)) {
            stopSelf()
            return START_NOT_STICKY
        }
        val open = PendingIntent.getActivity(
            this, 0, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE
        )
        val notification = Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_cane)
            .setContentTitle("CaneRelay")
            .setContentText("Kết nối ESP32-S3 và chuyển tiếp số đo")
            .setContentIntent(open)
            .setOngoing(true)
            .build()
        startForeground(1, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE)
        if (selected != address) {
            resetDevice()
            selected = address
        }
        rememberSelection = intent?.getBooleanExtra("remember", false) == true || address in remembered
        val device = adapter.getRemoteDevice(address)
        if (intent?.getBooleanExtra("pair", false) == true && device.bondState != BluetoothDevice.BOND_BONDED) {
            awaitingBond = true
            if (device.bondState == BluetoothDevice.BOND_NONE && !device.createBond()) {
                disconnect()
                status = "Android không thể bắt đầu ghép đôi với ESP32-S3."
                return START_NOT_STICKY
            }
        }
        connect()
        return START_NOT_STICKY
    }

    fun preferredDevice(): String? {
        if (!autoConnect) return null
        val preferred = preferences.getString(PREFERRED, null)?.takeIf { it in systemDevices }
        return connectedDevice ?: preferred ?: systemDevices.singleOrNull()
    }

    fun forget(address: String) {
        remembered = remembered - address
        val editor = preferences.edit().putStringSet("remembered", remembered)
        if (preferences.getString(PREFERRED, null) == address) editor.remove(PREFERRED)
        editor.apply()
    }

    fun disconnect() {
        autoConnect = false
        resetDevice()
        stopForeground(STOP_FOREGROUND_REMOVE)
        stopSelf()
        connect()
    }

    private fun resetDevice() {
        closeLink()
        awaitingBond = false
        rememberSelection = false
        selected = null
        if (saving) finishSave("Đã ngắt kết nối.")
        lastCommand = null
        failedId = null
    }

    private fun closeLink() {
        main.removeCallbacks(reconnect)
        val old = gatt
        gatt = null
        old?.disconnect()
        old?.close()
        settings = null
        thresholds = null
        reading = null
        main.removeCallbacks(expireReading)
        verifying = saving
        settingsStatus = if (saving) "Đang chờ ESP32-S3 kết nối lại…" else "Kết nối ESP32-S3 để đọc ngưỡng."
    }

    override fun onDestroy() {
        unregisterReceiver(bluetoothState)
        closeLink()
        main.removeCallbacksAndMessages(null)
        web.close()
        super.onDestroy()
    }

    private fun connect() {
        if (gatt != null) return
        main.removeCallbacks(reconnect)
        if (!bluetoothEnabled) {
            status = "Hãy bật Bluetooth"
            return
        }
        val address = selected
        if (address == null) {
            status = "Chọn ESP32-S3 qua Bluetooth của Android."
            return
        }
        val device = adapter.getRemoteDevice(address)
        if (awaitingBond && device.bondState != BluetoothDevice.BOND_BONDED) {
            status = "Đang chờ Android ghép đôi với ESP32-S3…"
            return
        }
        val connected = bluetooth.getConnectionState(device, BluetoothProfile.GATT) == BluetoothProfile.STATE_CONNECTED
        val waitForDevice = !connected && !awaitingBond
        awaitingBond = false
        status = if (connected) "Đang đọc kết nối Bluetooth của Android…" else "Đang chờ ESP32-S3…"
        gatt = device.connectGatt(this, waitForDevice, callback, BluetoothDevice.TRANSPORT_LE)
    }

    private fun retry() {
        closeLink()
        status = "Đang kết nối lại…"
        main.postDelayed(reconnect, 1500)
    }

    private fun withLink(link: BluetoothGatt, action: () -> Unit) {
        main.post { if (link === gatt) action() }
    }

    private val callback = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(link: BluetoothGatt, result: Int, state: Int) {
            withLink(link) {
                if (result != BluetoothGatt.GATT_SUCCESS || state == BluetoothProfile.STATE_DISCONNECTED) {
                    retry()
                } else if (state == BluetoothProfile.STATE_CONNECTED && !link.discoverServices()) {
                    retry()
                }
            }
        }

        override fun onServicesDiscovered(link: BluetoothGatt, result: Int) {
            withLink(link) {
                val service = link.getService(SERVICE)
                val characteristic = service?.getCharacteristic(TELEMETRY)
                val descriptor = characteristic?.getDescriptor(CCCD)
                if (result != BluetoothGatt.GATT_SUCCESS) {
                    retry()
                } else if (characteristic == null || descriptor == null) {
                    disconnect()
                    status = "Thiết bị này không có dịch vụ CaneRelay."
                } else if (!link.setCharacteristicNotification(characteristic, true) || !subscribe(link, descriptor)) {
                    retry()
                }
            }
        }

        override fun onDescriptorWrite(link: BluetoothGatt, descriptor: BluetoothGattDescriptor, result: Int) {
            withLink(link) {
                if (result != BluetoothGatt.GATT_SUCCESS) {
                    retry()
                    return@withLink
                }
                status = "Đã kết nối ESP32-S3"
                if (rememberSelection) {
                    val address = link.device.address
                    remembered = remembered + address
                    preferences.edit().putStringSet("remembered", remembered).putString(PREFERRED, address).apply()
                    rememberSelection = false
                }
                settings = link.getService(SERVICE)?.getCharacteristic(SETTINGS)
                val config = settings
                if (config == null) {
                    finishSave("Firmware hiện tại chưa hỗ trợ điều chỉnh ngưỡng.")
                } else if (!link.readCharacteristic(config)) {
                    finishSave("Không đọc được ngưỡng từ ESP32-S3.")
                }
            }
        }

        override fun onCharacteristicChanged(
            link: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray
        ) {
            if (characteristic.uuid == TELEMETRY) withLink(link) { receive(link, value) }
        }

        @Deprecated("Android 12")
        override fun onCharacteristicChanged(link: BluetoothGatt, characteristic: BluetoothGattCharacteristic) {
            val value = characteristic.value?.copyOf() ?: return
            onCharacteristicChanged(link, characteristic, value)
        }

        override fun onCharacteristicWrite(link: BluetoothGatt, characteristic: BluetoothGattCharacteristic, result: Int) {
            withLink(link) {
                if (saving && (result != BluetoothGatt.GATT_SUCCESS || !link.readCharacteristic(characteristic))) {
                    finishSave("Không ghi được ngưỡng. Kiểm tra ghép đôi Bluetooth.")
                }
            }
        }

        override fun onCharacteristicRead(
            link: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray, result: Int
        ) {
            if (characteristic.uuid == SETTINGS) withLink(link) { readSettings(value, result) }
        }

        @Deprecated("Android 12")
        override fun onCharacteristicRead(link: BluetoothGatt, characteristic: BluetoothGattCharacteristic, result: Int) {
            onCharacteristicRead(link, characteristic, characteristic.value?.copyOf() ?: byteArrayOf(), result)
        }
    }

    @Suppress("DEPRECATION")
    private fun subscribe(link: BluetoothGatt, descriptor: BluetoothGattDescriptor): Boolean {
        val enable = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
        if (Build.VERSION.SDK_INT >= 33) {
            return link.writeDescriptor(descriptor, enable) == BluetoothStatusCodes.SUCCESS
        }
        descriptor.value = enable
        return link.writeDescriptor(descriptor)
    }

    private fun receive(link: BluetoothGatt, packet: ByteArray) {
        val sample = decodeTelemetry(packet) ?: return
        reading = sample
        main.removeCallbacks(expireReading)
        main.postDelayed(expireReading, 3000)
        web.send(link.device.address, packet, failedId) { command ->
            if (link === gatt && command.id != lastCommand && !saving && thresholds != null) {
                save(command.thresholds, command.id)
            }
        }
    }

    @Suppress("DEPRECATION")
    fun save(values: Thresholds, remoteId: String? = null) {
        val link = gatt ?: return
        val config = settings ?: return
        if (!values.valid || thresholds == null || saving) return
        saving = true
        pending = values
        commandId = remoteId
        if (remoteId != null) lastCommand = remoteId
        settingsStatus = "Đang lưu cấu hình qua Bluetooth…"
        main.postDelayed(saveTimeout, 60_000)
        val mode = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
        val written = if (Build.VERSION.SDK_INT >= 33) {
            link.writeCharacteristic(config, values.encode(), mode) == BluetoothStatusCodes.SUCCESS
        } else {
            config.writeType = mode
            config.value = values.encode()
            link.writeCharacteristic(config)
        }
        if (!written) finishSave("Không ghi được ngưỡng.")
    }

    private fun readSettings(value: ByteArray, result: Int) {
        val actual = if (result == BluetoothGatt.GATT_SUCCESS && value.size == 5) {
            Thresholds.decode(value, 1)
        } else null
        if (actual == null) {
            finishSave("Không đọc được ngưỡng. Kiểm tra ghép đôi Bluetooth.")
            return
        }
        if (!saving) {
            thresholds = actual
            settingsStatus = "Đã đọc ngưỡng đang dùng."
        } else if (verifying) {
            thresholds = actual
            if (actual == pending) finishSave("Đã áp dụng hai ngưỡng.", true)
            else finishSave("Ngưỡng sau khi kết nối lại khác giá trị đã gửi.")
        } else if (value[0].toInt() == 1 && actual == pending) {
            settingsStatus = "Đã lưu. ESP32-S3 đang khởi động lại…"
        } else {
            finishSave("ESP32-S3 chưa xác nhận thao tác lưu.")
        }
    }

    private fun finishSave(message: String, success: Boolean = false) {
        main.removeCallbacks(saveTimeout)
        if (!success && commandId != null) failedId = commandId
        pending = null
        verifying = false
        saving = false
        commandId = null
        settingsStatus = message
    }
}

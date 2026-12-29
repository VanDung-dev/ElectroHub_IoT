package com.electrohub.canerelay

import android.Manifest
import android.bluetooth.BluetoothAdapter
import android.bluetooth.le.ScanResult
import android.companion.AssociationInfo
import android.companion.AssociationRequest
import android.companion.BluetoothLeDeviceFilter
import android.companion.CompanionDeviceManager
import android.content.ComponentName
import android.content.Intent
import android.content.IntentSender
import android.content.ServiceConnection
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.IBinder
import android.provider.Settings
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.IntentSenderRequest
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Switch
import androidx.compose.material3.Tab
import androidx.compose.material3.TabRow
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import java.util.Locale

class MainActivity : ComponentActivity() {
    private var relay by mutableStateOf<RelayService?>(null)
    private var bound = false
    private var needsPermission by mutableStateOf(false)
    private var choosing by mutableStateOf(false)
    private var rememberDevice by mutableStateOf(true)
    private var chooserMessage by mutableStateOf<String?>(null)
    private val requestNotifications = registerForActivityResult(ActivityResultContracts.RequestPermission()) {}
    private val requestBluetooth = registerForActivityResult(ActivityResultContracts.RequestPermission()) {
        bindRelay()
        if (!needsPermission && Build.VERSION.SDK_INT >= 33 &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            requestNotifications.launch(Manifest.permission.POST_NOTIFICATIONS)
        }
    }
    private val enableBluetooth = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) {
        relay?.refreshBluetooth()
    }
    private val systemPicker = registerForActivityResult(ActivityResultContracts.StartIntentSenderForResult()) { result ->
        choosing = false
        if (result.resultCode == RESULT_OK) {
            val address = result.data?.let(::chosenAddress)
            if (address == null) chooserMessage = "Android chưa trả về địa chỉ thiết bị."
            else select(address, rememberDevice, pair = true)
        }
    }

    @Suppress("DEPRECATION")
    private fun chosenAddress(data: Intent): String? {
        if (Build.VERSION.SDK_INT >= 33) {
            val info = data.getParcelableExtra(CompanionDeviceManager.EXTRA_ASSOCIATION, AssociationInfo::class.java)
            if (info?.deviceMacAddress != null) return info.deviceMacAddress.toString().uppercase(Locale.ROOT)
        }
        return data.getParcelableExtra<ScanResult>(CompanionDeviceManager.EXTRA_DEVICE)?.device?.address
    }

    private fun chooseDevice() {
        chooserMessage = null
        if (!packageManager.hasSystemFeature(PackageManager.FEATURE_COMPANION_DEVICE_SETUP)) {
            startActivity(Intent(Settings.ACTION_BLUETOOTH_SETTINGS))
            return
        }
        choosing = true
        val request = AssociationRequest.Builder()
            .addDeviceFilter(BluetoothLeDeviceFilter.Builder().build())
            .setSingleDevice(false)
            .build()
        val callback = object : CompanionDeviceManager.Callback() {
            override fun onAssociationPending(intentSender: IntentSender) {
                systemPicker.launch(IntentSenderRequest.Builder(intentSender).build())
            }

            @Deprecated("Android 12")
            override fun onDeviceFound(chooserLauncher: IntentSender) {
                onAssociationPending(chooserLauncher)
            }

            override fun onFailure(error: CharSequence?) {
                choosing = false
                chooserMessage = "Android chưa tìm thấy thiết bị. Hãy thử lại."
            }
        }
        val manager = getSystemService(CompanionDeviceManager::class.java)
        if (Build.VERSION.SDK_INT >= 33) manager.associate(request, mainExecutor, callback)
        else manager.associate(request, callback, null)
    }

    private val connection = object : ServiceConnection {
        override fun onServiceConnected(name: ComponentName, binder: IBinder) {
            relay = (binder as RelayService.LocalBinder).service
        }

        override fun onServiceDisconnected(name: ComponentName) {
            relay = null
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent {
            MaterialTheme {
                Scaffold { padding ->
                    Column(Modifier.fillMaxSize().padding(padding)) {
                        val service = relay
                        when {
                            needsPermission -> BluetoothPermissionPage()
                            service == null -> Text("Đang khởi tạo Bluetooth…", Modifier.padding(20.dp))
                            else -> Pages(service)
                        }
                    }
                }
            }
        }
        if (savedInstanceState == null && !hasBluetoothAccess()) {
            requestBluetooth.launch(Manifest.permission.BLUETOOTH_CONNECT)
        }
    }

    private fun hasBluetoothAccess() =
        checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED

    @Composable
    private fun BluetoothPermissionPage() {
        Column(Modifier.padding(20.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            Text("Quyền Bluetooth", style = MaterialTheme.typography.titleLarge)
            Text("Cho phép CaneRelay truy cập Thiết bị ở gần để đọc số đo từ ESP32-S3 qua Bluetooth LE.")
            Button(onClick = { requestBluetooth.launch(Manifest.permission.BLUETOOTH_CONNECT) }) {
                Text("Cho phép Thiết bị ở gần")
            }
            TextButton(onClick = {
                startActivity(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.fromParts("package", packageName, null)))
            }) {
                Text("Mở Cài đặt ứng dụng")
            }
        }
    }

    override fun onResume() {
        super.onResume()
        bindRelay()
    }

    private fun bindRelay() {
        needsPermission = !hasBluetoothAccess()
        if (needsPermission || bound) return
        bound = bindService(Intent(this, RelayService::class.java), connection, BIND_AUTO_CREATE)
    }

    override fun onStop() {
        if (bound) unbindService(connection)
        bound = false
        relay = null
        super.onStop()
    }

    private fun select(address: String, remember: Boolean, pair: Boolean = false) {
        chooserMessage = null
        val intent = Intent(this, RelayService::class.java)
            .putExtra("address", address)
            .putExtra("remember", remember)
            .putExtra("pair", pair)
        startForegroundService(intent)
    }

    @Composable
    private fun Pages(service: RelayService) {
        val preferred = service.preferredDevice()
        LaunchedEffect(service, preferred) {
            if (preferred != null && service.selected == null && !choosing) select(preferred, rememberDevice)
        }
        var page by rememberSaveable { mutableIntStateOf(0) }
        val labels = listOf("Kết nối", "Thông tin", "Cấu hình")
        TabRow(selectedTabIndex = page) {
            labels.forEachIndexed { index, label ->
                Tab(selected = page == index, onClick = { page = index }, text = { Text(label) })
            }
        }
        Column(
            Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(20.dp),
            verticalArrangement = Arrangement.spacedBy(16.dp)
        ) {
            when (page) {
                0 -> ConnectionPage(service)
                1 -> InformationPage(service.reading)
                2 -> ConfigurationPage(service)
            }
        }
    }

    @Composable
    private fun ConnectionPage(service: RelayService) {
        Text(chooserMessage ?: service.status, style = MaterialTheme.typography.titleLarge)
        if (service.selected != null) {
            Button(onClick = service::disconnect) { Text("Ngắt kết nối ESP32-S3") }
        } else if (service.bluetoothEnabled) {
            Button(onClick = ::chooseDevice, enabled = !choosing) {
                Text(if (choosing) "Đang chờ Android…" else "Chọn ESP32-S3 trên Android")
            }
        }
        if (!service.bluetoothEnabled) {
            Button(onClick = { enableBluetooth.launch(Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE)) }) {
                Text("Bật Bluetooth")
            }
        }
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Text("Ghi nhớ khi kết nối", Modifier.weight(1f))
            Switch(checked = rememberDevice, onCheckedChange = { rememberDevice = it })
        }
        Text("Thiết bị đã nhớ", style = MaterialTheme.typography.titleMedium)
        if (service.remembered.isEmpty()) Text("Chưa ghi nhớ thiết bị nào.")
        service.remembered.sorted().forEach { address ->
            DeviceRow(service, address, true)
        }
        val devices = (service.systemDevices + listOfNotNull(service.selected)).distinct() - service.remembered
        if (devices.isNotEmpty()) {
            Text("Thiết bị Bluetooth của Android", style = MaterialTheme.typography.titleMedium)
            devices.forEach { address -> DeviceRow(service, address, rememberDevice) }
        }
    }

    @Composable
    private fun DeviceRow(service: RelayService, address: String, rememberDevice: Boolean) {
        Card(
            modifier = Modifier.fillMaxWidth(),
            onClick = { select(address, rememberDevice) },
            enabled = service.selected != address
        ) {
            Row(Modifier.padding(14.dp), verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text("ESP32-S3", style = MaterialTheme.typography.titleMedium)
                    Text(address, style = MaterialTheme.typography.bodySmall)
                    if (service.selected == address) Text("Đã chọn")
                }
                if (address in service.remembered) {
                    TextButton(onClick = { service.forget(address) }) { Text("Quên") }
                }
            }
        }
    }
}

@Composable
private fun InformationPage(reading: Telemetry?) {
    if (reading == null) {
        Text("Chưa có số đo mới từ ESP32-S3.")
        return
    }
    fun distance(value: Double?) = value?.let { String.format(Locale.getDefault(), "%.1f cm", it) } ?: "—"
    fun ready(state: Boolean?) = when (state) {
        null -> "—"
        true -> "Sẵn sàng"
        false -> "Lỗi khởi tạo"
    }
    fun alert(active: Boolean?) = when {
        !reading.enabled -> "Tạm dừng"
        active == null -> "Firmware cũ"
        active -> "Đang cảnh báo"
        else -> "Yên lặng"
    }
    val obstacle = distance(reading.obstacle)
    val sensorStatus = when (reading.obstacleValid) {
        true -> "Đang đo"
        false -> "Không có vật cản hợp lệ"
        null -> "—"
    }
    Metrics(
        "Độ sâu · VL53L1X",
        "Khoảng cách đo" to distance(reading.depth),
        "Ngưỡng rung" to (reading.thresholds?.let { "${it.depth} cm" } ?: "Firmware cũ"),
        "Cảm biến" to reading.tofStatus,
        "Cảnh báo rung" to alert(reading.depthAlert)
    )
    Metrics(
        "Vật cản · HY-SR04",
        "Khoảng cách" to if (reading.obstacleValid == false && reading.obstacle != null) "$obstacle (mẫu cũ)" else obstacle,
        "Ngưỡng còi" to (reading.thresholds?.let { "${it.obstacle} cm" } ?: "Firmware cũ"),
        "Cảm biến" to sensorStatus,
        "Cảnh báo loa" to alert(reading.obstacleAlert)
    )
    Metrics(
        "Thiết bị",
        "Hệ thống" to if (reading.enabled) "Bật" else "Tạm dừng",
        "Motor" to ready(reading.motorReady),
        "Loa" to ready(reading.buzzerReady),
        "TFT" to ready(reading.tftReady),
        "Pin" to (reading.battery?.let { "$it%" } ?: "Chưa có dữ liệu")
    )
}

@Composable
private fun Metrics(title: String, vararg rows: Pair<String, String>) {
    Card(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            Text(title, style = MaterialTheme.typography.titleMedium)
            HorizontalDivider()
            for ((label, value) in rows) {
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    Text(label, Modifier.weight(1f))
                    Text(value, color = MaterialTheme.colorScheme.primary)
                }
            }
        }
    }
}

@Composable
private fun ConfigurationPage(service: RelayService) {
    val current = service.thresholds
    var depth by rememberSaveable(current) { mutableStateOf(current?.depth?.toString().orEmpty()) }
    var obstacle by rememberSaveable(current) { mutableStateOf(current?.obstacle?.toString().orEmpty()) }
    val values = Thresholds(depth.toIntOrNull() ?: 0, obstacle.toIntOrNull() ?: 0)
    val editable = current != null && !service.saving
    Text("Ngưỡng cảnh báo", style = MaterialTheme.typography.titleLarge)
    OutlinedTextField(
        depth, { depth = it }, enabled = editable, singleLine = true,
        label = { Text("Độ sâu gây rung (cm)") },
        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
        modifier = Modifier.fillMaxWidth()
    )
    OutlinedTextField(
        obstacle, { obstacle = it }, enabled = editable, singleLine = true,
        label = { Text("Vật cản gây kêu (cm)") },
        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
        modifier = Modifier.fillMaxWidth()
    )
    Button(onClick = { service.save(values) }, enabled = editable && values.valid) {
        Text("Lưu cấu hình")
    }
    Text(if (editable && !values.valid) "Độ sâu từ 4–400 cm, vật cản từ 4–200 cm." else service.settingsStatus)
}

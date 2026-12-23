# Theo dõi khoảng cách ESP32-S3 qua Bluetooth

ESP32-S3 đọc khoảng cách từ VL53L1X và gửi gói trạng thái qua Bluetooth Low Energy (BLE) mỗi 250 ms. Cấu hình đã chạy với iPhone dùng Bluefy để nhận BLE và gửi số đo qua Tailscale về Mac.

```text
VL53L1X → ESP32-S3 → BLE → Bluefy trên iPhone → HTTPS qua Tailscale → bộ nhận trên Mac → trang theo dõi
```

## Mạch và firmware

Firmware dùng bo **ESP32-S3-USB-OTG**, môi trường PlatformIO `esp32s3usbotg`, Arduino và thư viện Pololu VL53L1X. Các chân tín hiệu theo firmware hiện tại.

| Phần cứng | Chân ESP32-S3 |
| --- | --- |
| VL53L1X | SDA ở GPIO8, SCL ở GPIO9 |
| Còi thụ động | Tín hiệu PWM ở GPIO5 |
| Hai module motor rung | Hai chân điều khiển `IN` dùng chung tín hiệu PWM GPIO4 |
| Nút vật lý | GPIO7 nối GND khi nhấn, dùng `INPUT_PULLUP` |

Để nạp firmware, nối ESP32 với Mac bằng USB và chọn **Upload** trong PlatformIO, hoặc chạy lệnh sau từ thư mục `IOT`.

```sh
pio run -e esp32s3usbotg -t upload
```

ESP32 phát BLE với tên **ESP32-S3**. Sau khi bật nguồn, nhấn nút vật lý để bật hoặc tắt cảnh báo. Còi và motor do ESP32 điều khiển tại chỗ. Web vẫn nhận số đo khi cảnh báo đang tắt.

## Nhận số đo trên Mac qua iPhone

### 1. Chuẩn bị

- Bật Tailscale trên Mac và iPhone. Cả hai dùng cùng tailnet, với quyền từ iPhone truy cập HTTPS của Mac. Bật **MagicDNS** và **HTTPS Certificates** trong phần DNS của tailnet. [Hướng dẫn Tailscale Serve](https://tailscale.com/docs/features/tailscale-serve)
- Cài [Bluefy – Web BLE Browser](https://apps.apple.com/app/bluefy-web-ble-browser/id1492822055) trên iPhone.
- Chuẩn bị Python 3 trên Mac để chạy `main.py`. Bộ nhận dùng thư viện chuẩn Python.

### 2. Chạy bộ nhận trên Mac

Trong Terminal thứ nhất, mở thư mục `IOT` và chạy:

   ```sh
   python3 main.py
   ```

Bộ nhận lắng nghe ở `127.0.0.1:8765` và in **Mã gửi dữ liệu của phiên này**. Giữ Terminal mở và dùng mã 32 ký tự này để đăng ký gửi dữ liệu từ iPhone. Mỗi lần chạy lại bộ nhận sẽ có một mã mới.

### 3. Mở đường HTTPS qua Tailscale

Trong Terminal thứ hai trên Mac, chạy:

   ```sh
   tailscale serve 8765
   ```

Nếu Tailscale.app đã cài nhưng lệnh `tailscale` chưa có trong PATH, dùng lệnh sau. [Tailscale CLI trên macOS](https://tailscale.com/docs/reference/tailscale-cli?tab=macos)

   ```sh
   TAILSCALE_BE_CLI=1 /Applications/Tailscale.app/Contents/MacOS/Tailscale serve 8765
   ```

Serve hiển thị địa chỉ HTTPS của Mac trong tailnet và chuyển yêu cầu về `http://127.0.0.1:8765`. Giữ Terminal này mở trong lúc sử dụng.

| Mục đích | Địa chỉ trong cấu hình đã chạy |
| --- | --- |
| Kết nối ESP32 và gửi số đo từ iPhone | [Trang gửi, mở trong Bluefy](https://nlvds-macbook-pro.tail6537e7.ts.net/?relay=iphone) |
| Kiểm tra iPhone vào được bộ nhận qua Tailscale | [Trang theo dõi qua Tailscale](https://nlvds-macbook-pro.tail6537e7.ts.net/iphone) |
| Xem số đo trên Mac | [Trang theo dõi trên Mac](http://127.0.0.1:8765/iphone) |

Khi đổi máy hoặc tailnet, lấy tên máy và cổng từ kết quả lệnh Serve. Nếu cổng HTTPS 443 đang được dùng, có thể chạy `tailscale serve --https=8443 8765` rồi dùng địa chỉ HTTPS có kèm cổng được in ra.

### 4. Kết nối ESP32 trong Bluefy

1. Bật Bluetooth và Tailscale trên iPhone. Đặt iPhone gần gậy. Nếu nRF Connect hoặc trang trên Mac đang kết nối trực tiếp với ESP32, bấm **Disconnect** hoặc **Ngắt kết nối** ở đó.
2. Mở app **Bluefy** từ màn hình chính. Dán địa chỉ HTTPS của Mac với đuôi `/?relay=iphone` vào thanh địa chỉ **bên trong Bluefy**. [Hướng dẫn kết nối BLE trong Bluefy](https://bluefy.app/guide.html)
3. Dán mã từ Terminal chạy `main.py` vào ô **Mã gửi dữ liệu từ Terminal trên Mac**. Bấm **Kết nối ESP32 và gửi về Mac**, cấp quyền Bluetooth và chọn **ESP32-S3**.
4. Chờ trang báo **Mac đang nhận dữ liệu**. Giữ tab Bluefy mở và đặt iPhone trong tầm BLE của gậy khi chuyển tiếp.
5. Mở [trang theo dõi trên Mac](http://127.0.0.1:8765/iphone). Di chuyển một vật trước cảm biến và kiểm tra số đo thay đổi trên Mac. Trang xóa số đo cũ khi bộ nhận không có gói mới trong 3 giây.

### Xử lý sự cố

| Hiện tượng | Cách kiểm tra |
| --- | --- |
| Nút **Kết nối ESP32 và gửi về Mac** bị mờ | Sao chép địa chỉ, mở Bluefy từ màn hình chính rồi dán vào thanh địa chỉ của Bluefy. Safari có thể mở trang theo dõi để kiểm tra đường mạng. |
| iPhone chưa thấy ESP32-S3 | Cấp quyền Bluetooth cho Bluefy, đưa iPhone lại gần bo và ngắt phiên BLE đang mở trong nRF Connect hoặc Chrome trên Mac. Có thể dùng nRF Connect để quét thử, rồi ngắt trước khi mở Bluefy. |
| iPhone không mở được địa chỉ `.ts.net` | Kiểm tra Tailscale đang kết nối trên cả hai máy và hai Terminal trên Mac vẫn chạy. Dùng `tailscale serve status --json` để xem cấu hình proxy, bao gồm phiên Serve đang chạy foreground. Nếu cần, kết nối lại Tailscale trên iPhone và mở trang `/iphone` trong Safari. |
| Mac báo **Chưa có dữ liệu mới từ iPhone** | Kiểm tra Bluefy đã kết nối ESP32 và đang mở tab gửi số đo. Nếu trang báo sai mã, dán mã hiện tại từ Terminal chạy `main.py`. |

### Dùng app CaneRelay

App native cũng dùng chung bộ nhận trên Mac. Sinh Xcode project từ thư mục gốc của dự án bằng XcodeGen:

```sh
xcodegen generate --spec ios/project.yml
```

Mở `ios/CaneRelay.xcodeproj` bằng Xcode, chọn team trong **Signing & Capabilities**, chọn iPhone thật chạy iOS 16 trở lên rồi bấm **Run**. Trong app, bấm **Kết nối ESP32-S3** và cấp quyền Bluetooth. Để chuyển tiếp, nhập địa chỉ HTTPS gốc của Mac cùng mã gửi dữ liệu, bấm **Gửi dữ liệu về MacBook** rồi giữ app mở.

## Kết nối Bluetooth trực tiếp từ Mac

Dùng chế độ này để xem trạng thái hoặc chỉnh ngưỡng qua Web Bluetooth. Từ thư mục `IOT`, chạy:

```sh
python3 -m http.server 8000 --bind 127.0.0.1 --directory web
```

Ngắt phiên BLE trên iPhone nếu đang chạy, rồi mở [trang kết nối trực tiếp](http://localhost:8000) bằng Chrome trên Mac. Bấm **Kết nối Bluetooth** và chọn **ESP32-S3**. [Tài liệu Web Bluetooth của Chrome](https://developer.chrome.com/docs/capabilities/bluetooth)

## Kiểm tra thiết bị và đổi ngưỡng

- **Trạng thái hệ thống** hiển thị khả năng nhận mẫu đo từ VL53L1X, trạng thái cảnh báo, kết quả khởi tạo hai đầu ra PWM và việc ESP32 đã ghi nhận lần nhấn nút kể từ lần khởi động gần nhất. Để kiểm tra motor thực sự rung và còi thực sự kêu, bật cảnh báo rồi đưa vật lại gần cảm biến.
- **Ngưỡng khoảng cách** đọc bốn giá trị đang dùng trên ESP32. Nhập số nguyên từ 4 đến 400 cm theo thứ tự tăng dần từ cảnh báo liên tục, bắt đầu rung, bíp nhanh đến giới hạn cảnh báo.
- Bấm **Lưu và khởi động lại** để lưu cả bốn ngưỡng vào bộ nhớ của ESP32. Nếu máy yêu cầu ghép đôi, nhập mã mặc định **482731**. ESP32 xác nhận kết quả ghi rồi tự khởi động lại.
- Sau khi ESP32 ngắt Bluetooth để khởi động lại, bấm **Kết nối Bluetooth** để đọc lại các ngưỡng. Cảnh báo về trạng thái tắt như lúc bật nguồn, bấm nút vật lý để bật lại.

## Dữ liệu BLE

- Dịch vụ GATT `5373be34-d9fa-4974-b0fc-70564db1a5d4`
- Characteristic thông báo `df2e911c-a4c4-4f93-8abd-a5a0a0f1bd63`
- Characteristic cài đặt `a2fcb908-f39e-434b-9607-6d778b2d53e2`, ghi qua liên kết BLE đã ghép đôi và xác thực bằng mã

Mỗi notification chứa 5 byte.

| Byte | Nội dung |
| --- | --- |
| 0–1 | Khoảng cách theo mm, số nguyên không dấu little-endian. `0xffff` là số đo không hợp lệ. |
| 2 | Bit 0 cảnh báo bật, bit 1 cảm biến đã khởi tạo, bit 2 PWM motor sẵn sàng, bit 3 PWM còi sẵn sàng, bit 4 đã ghi nhận lần nhấn nút, bit 5 đã nhận mẫu đo trong 500 ms qua, bit 6 mẫu gần nhất hợp lệ, bit 7 có trạng thái mở rộng. |
| 3 | Vùng khoảng cách, số nguyên có dấu từ `-1` (chưa có vùng) đến `3` (gần nhất). |
| 4 | Mức PWM của động cơ rung, từ `0` đến `255`. |

Characteristic cài đặt nhận bốn số nguyên không dấu 16 bit little-endian theo thứ tự giới hạn cảnh báo, bíp nhanh, bắt đầu rung, cảnh báo liên tục. Kết quả đọc có thêm một byte đầu cho trạng thái thao tác gồm `0` chưa lưu, `1` đã lưu và sẽ khởi động lại, `2` ngưỡng không hợp lệ, `3` lỗi ghi bộ nhớ. Bốn ngưỡng mặc định là 200, 150, 100 và 50 cm.

Khi chuyển tiếp, iPhone gửi nguyên gói 5 byte đến `POST /api/telemetry` với mã phiên trong header `Authorization: Bearer …`. Trang theo dõi đọc mẫu mới nhất từ `GET /api/telemetry`. Bộ nhận lưu mẫu mới nhất trong bộ nhớ.

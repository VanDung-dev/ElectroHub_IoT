# Theo dõi khoảng cách ESP32-S3 qua Bluetooth

ESP32-S3 đọc khoảng cách từ VL53L1X và HY-SR04, gửi gói trạng thái qua Bluetooth Low Energy (BLE) mỗi 250 ms. App CaneRelay trên iPhone hiển thị số đo, điều chỉnh ngưỡng cảnh báo trực tiếp qua BLE và có thể chuyển tiếp số đo qua Tailscale về Mac.

```text
VL53L1X/HY-SR04 → ESP32-S3 ↔ BLE ↔ CaneRelay trên iPhone ↔ HTTPS qua Tailscale ↔ Mac (dashboard + SQLite)
                              ↔ BLE ↔ Chrome trên Mac (kết nối trực tiếp)
```

## Mạch và firmware

Firmware dùng bo **ESP32-S3-USB-OTG**, môi trường PlatformIO `esp32s3usbotg`, Arduino và thư viện Pololu VL53L1X. Các chân tín hiệu theo firmware hiện tại.

| Phần cứng | Chân ESP32-S3 |
| --- | --- |
| VL53L1X | SDA ở GPIO8, SCL ở GPIO9 |
| HY-SR04 | TRIG GPIO15, ECHO GPIO16 qua cầu phân áp |
| Còi thụ động | Tín hiệu PWM ở GPIO5 |
| Hai module motor rung | Hai chân điều khiển `IN` dùng chung tín hiệu PWM GPIO4 |
| Nút vật lý | GPIO7 nối GND khi nhấn, dùng `INPUT_PULLUP` |

Để nạp firmware, nối ESP32 với Mac bằng USB và chọn **Upload** trong PlatformIO, hoặc chạy lệnh sau từ thư mục `IOT`.

```sh
pio run -e esp32s3usbotg -t upload
```

ESP32 phát BLE với tên **ESP32-S3**. Hệ thống mặc định bật khi cấp nguồn và nhấn nút vật lý để bật hoặc tắt cảnh báo. VL53L1X đo độ sâu so với mốc mặt đất và điều khiển motor rung. HY-SR04 đo vật cản phía trước và điều khiển loa. Hai cảnh báo hoạt động độc lập. App và web vẫn nhận số đo khi cảnh báo đang tắt.

## Nhận số đo trên Mac qua iPhone

### 1. Chuẩn bị

- Bật Tailscale trên Mac và iPhone, đăng nhập cùng một tài khoản. Bật **MagicDNS** và **HTTPS Certificates** trong phần DNS của tailnet, đồng thời cho phép iPhone truy cập HTTPS của Mac. [Hướng dẫn Tailscale Serve](https://tailscale.com/docs/features/tailscale-serve)
- Sử dụng app CaneRelay trên iPhone. [Bluefy – Web BLE Browser](https://apps.apple.com/app/bluefy-web-ble-browser/id1492822055) cũng có thể chuyển tiếp số đo.
- Chuẩn bị Python 3 trên Mac để chạy `main.py`. Bộ nhận dùng thư viện chuẩn Python.

### 2. Chạy bộ nhận trên Mac

Trong Terminal thứ nhất, mở thư mục `IOT` và chạy:

   ```sh
   python3 main.py
   ```

Bộ nhận lắng nghe ở `127.0.0.1:8765` và tự lấy danh tính tài khoản Tailscale của Mac. Mỗi gói số đo nhận được được lưu vào `data/telemetry.sqlite3` cùng thời điểm, thiết bị, nguồn kết nối, hai khoảng cách và trạng thái cảnh báo. Dashboard hiển thị 20 mẫu gần nhất, kể cả sau khi server khởi động lại. Giữ Terminal mở trong lúc sử dụng.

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
| Kiểm tra iPhone vào được bộ nhận qua Tailscale | [Trang theo dõi qua Tailscale](https://nlvds-macbook-pro.tail6537e7.ts.net/) |
| Xem số đo trên Mac | [Trang theo dõi trên Mac](http://127.0.0.1:8765/) |

Khi đổi máy hoặc tailnet, lấy tên máy và cổng từ kết quả lệnh Serve. Nếu cổng HTTPS 443 đang được dùng, có thể chạy `tailscale serve --https=8443 8765` rồi dùng địa chỉ HTTPS có kèm cổng được in ra.

### 4. Kết nối ESP32 trong Bluefy

1. Bật Bluetooth và Tailscale trên iPhone. Đặt iPhone gần gậy. Nếu nRF Connect hoặc trang trên Mac đang kết nối trực tiếp với ESP32, bấm **Disconnect** hoặc **Ngắt kết nối** ở đó.
2. Mở app **Bluefy** từ màn hình chính. Dán địa chỉ HTTPS của Mac với đuôi `/?relay=iphone` vào thanh địa chỉ **bên trong Bluefy**. [Hướng dẫn kết nối BLE trong Bluefy](https://bluefy.app/guide.html)
3. Bấm **Kết nối ESP32 và gửi về Mac**, cấp quyền Bluetooth và chọn **ESP32-S3**.
4. Chờ trang báo **Mac đang nhận dữ liệu**. Giữ tab Bluefy mở và đặt iPhone trong tầm BLE của gậy khi chuyển tiếp.
5. Mở [trang theo dõi trên Mac](http://127.0.0.1:8765/). Di chuyển một vật trước cảm biến và kiểm tra số đo thay đổi trên Mac. Trang xóa số đo cũ khi bộ nhận không có gói mới trong 3 giây.

### Xử lý sự cố

| Hiện tượng | Cách kiểm tra |
| --- | --- |
| Nút **Kết nối ESP32 và gửi về Mac** bị mờ | Sao chép địa chỉ, mở Bluefy từ màn hình chính rồi dán vào thanh địa chỉ của Bluefy. Safari có thể mở trang theo dõi để kiểm tra đường mạng. |
| iPhone chưa thấy ESP32-S3 | Cấp quyền Bluetooth cho Bluefy, đưa iPhone lại gần bo và ngắt phiên BLE đang mở trong nRF Connect hoặc Chrome trên Mac. Có thể dùng nRF Connect để quét thử, rồi ngắt trước khi mở Bluefy. |
| iPhone không mở được địa chỉ `.ts.net` | Kiểm tra Tailscale đang kết nối trên cả hai máy và hai Terminal trên Mac vẫn chạy. Dùng `tailscale serve status --json` để xem cấu hình proxy, bao gồm phiên Serve đang chạy foreground. Nếu cần, kết nối lại Tailscale trên iPhone và mở địa chỉ HTTPS gốc trong Safari. |
| Mac báo **Chưa có dữ liệu mới từ iPhone** | Kiểm tra CaneRelay hoặc Bluefy đã kết nối ESP32 và đang chuyển tiếp. Nếu bị từ chối gửi dữ liệu, kiểm tra hai thiết bị đăng nhập cùng tài khoản Tailscale. |

### Dùng app CaneRelay

App native cũng dùng chung bộ nhận trên Mac. Sinh Xcode project từ thư mục gốc của dự án bằng XcodeGen:

```sh
xcodegen generate --spec ios/project.yml
```

Mở `ios/CaneRelay.xcodeproj` bằng Xcode, chọn team trong **Signing & Capabilities**, chọn iPhone thật chạy iOS 16 trở lên rồi bấm **Run**. App có ba trang Kết nối, Thông tin và Cấu hình. Cấp quyền Bluetooth, chọn ESP32-S3 trong danh sách. App ghi nhớ thiết bị theo mặc định và tự chọn thiết bị đã nhớ gần nhất khi mở lại. Có thể chọn thiết bị khác hoặc quên thiết bị đã lưu. App hiển thị số đo và cho phép chỉnh hai ngưỡng ngay cả khi Mac tắt. Để chuyển tiếp, nhập địa chỉ HTTPS gốc của Mac, bấm **Gửi dữ liệu về MacBook** rồi giữ app mở. Địa chỉ được lưu trong cài đặt của app.

## Kết nối Bluetooth trực tiếp từ Mac

Dùng Chrome trên Mac và mở [dashboard](http://127.0.0.1:8765/) khi `main.py` đang chạy. Bấm **Kết nối Bluetooth trực tiếp**, chọn ESP32-S3 và cấp quyền. Mac đọc số đo, lưu vào cùng cơ sở dữ liệu SQLite và chỉnh ngưỡng trực tiếp qua BLE. Ngắt phiên BLE trên iPhone nếu đang kết nối cùng thiết bị.

Khi chỉ cần trang Web Bluetooth độc lập, có thể chạy:

```sh
python3 -m http.server 8000 --bind 127.0.0.1 --directory web
```

Ngắt phiên BLE trên iPhone nếu đang chạy, rồi mở [trang kết nối trực tiếp](http://localhost:8000) bằng Chrome trên Mac. Bấm **Kết nối Bluetooth** và chọn **ESP32-S3**. [Tài liệu Web Bluetooth của Chrome](https://developer.chrome.com/docs/capabilities/bluetooth)

## Kiểm tra thiết bị và đổi ngưỡng

- **Độ sâu gây rung** từ 4 đến 400 cm, mặc định 20 cm. Motor rung khi độ sâu vượt ngưỡng hoặc khi mất tín hiệu ToF sau khi đã lấy mốc.
- **Vật cản gây kêu** từ 4 đến 200 cm, mặc định 50 cm. Loa kêu khi HY-SR04 đo được vật cản cách ngưỡng này trở xuống.
- Bấm **Lưu cấu hình** trong CaneRelay hoặc dashboard để lưu hai ngưỡng. Khi nhận qua iPhone, dashboard gửi yêu cầu đến đúng thiết bị đang chuyển tiếp và xác nhận sau khi nhận lại ngưỡng đã áp dụng. iPhone có thể yêu cầu xác nhận ghép đôi BLE lần đầu; không cần nhập mã. ESP32 xác nhận kết quả ghi rồi tự khởi động lại.
- CaneRelay tự kết nối lại và đọc các ngưỡng vừa lưu. Khi dùng Web Bluetooth trực tiếp, bấm **Kết nối Bluetooth trực tiếp** để đọc lại. ESP32 bật cảnh báo và lấy mốc mặt đất mới khi khởi động.

## Dữ liệu BLE

- Dịch vụ GATT `5373be34-d9fa-4974-b0fc-70564db1a5d4`
- Characteristic thông báo `df2e911c-a4c4-4f93-8abd-a5a0a0f1bd63`
- Characteristic cài đặt `a2fcb908-f39e-434b-9607-6d778b2d53e2`, chỉ đọc/ghi qua liên kết BLE đã ghép đôi và mã hóa

Firmware mới gửi notification 16 byte. Các bộ nhận cập nhật vẫn hiển thị gói 5 và 12 byte từ firmware cũ, với phần cấu hình hai ngưỡng cần firmware mới.

| Byte | Nội dung |
| --- | --- |
| 0–1 | Khoảng cách vật cản HY-SR04 theo mm, số nguyên không dấu little-endian. `0xffff` là số đo không hợp lệ cho tất cả các trường khoảng cách. |
| 2 | Trạng thái tổng hợp tương thích gói cũ. Bit 0 cảnh báo bật, bit 1 cảm biến sẵn sàng, bit 2 PWM motor sẵn sàng, bit 3 PWM còi sẵn sàng, bit 4 đã ghi nhận lần nhấn nút, bit 5 có mẫu đo gần đây, bit 6 có mẫu hợp lệ, bit 7 có trạng thái mở rộng. |
| 3 | Vùng cảnh báo theo định dạng cũ (0–3). |
| 4 | Mức PWM của động cơ rung, từ `0` đến `255`. |
| 5 | Phiên bản gói dữ liệu (`3`). |
| 6–7 | Khoảng cách VL53L1X theo mm. |
| 8–9 | Mốc mặt đất VL53L1X theo mm. |
| 10 | Bit 0 cảnh báo độ sâu, bit 1 cảnh báo vật cản. |
| 11 | Bit 0 ToF đã khởi tạo, bit 1 ToF có mẫu mới trong 500 ms, bit 2 mẫu ToF hợp lệ, bit 3 mẫu HY-SR04 hợp lệ, bit 4 đã khởi tạo TFT. |
| 12–13 | Ngưỡng độ sâu được áp dụng (cm). |
| 14–15 | Ngưỡng vật cản được áp dụng (cm). |

Characteristic cài đặt nhận hai số nguyên không dấu 16 bit little-endian (4 byte), theo thứ tự độ sâu gây rung và khoảng cách vật cản gây kêu. Kết quả đọc (5 byte) có một byte đầu cho trạng thái `0` chưa lưu, `1` đã lưu và sẽ khởi động lại, `2` ngưỡng không hợp lệ, `3` lỗi ghi bộ nhớ. Hai ngưỡng được lưu tại ESP32 và có hiệu lực sau khi khởi động lại.

Khi chuyển tiếp, iPhone gửi nguyên gói BLE đến `POST /api/telemetry` qua Tailscale Serve, cùng UUID thiết bị trong header `X-Cane-Device-ID`. Backend xác thực tài khoản Tailscale và chỉ lắng nghe trên loopback. Mac kết nối BLE trực tiếp gửi gói đến `POST /api/local-telemetry`. Dashboard đọc trạng thái và lịch sử SQLite từ `GET /api/dashboard`. Yêu cầu cấu hình từ dashboard gửi tới `POST /api/settings` và được trả về cho CaneRelay trong phản hồi của gói đo tiếp theo. Backend đánh dấu đã áp dụng khi nhận đúng hai ngưỡng thực tế từ thiết bị đang được cấu hình.

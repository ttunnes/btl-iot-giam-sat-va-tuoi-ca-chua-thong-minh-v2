#Hệ Thống Giám Sát & Tưới Cà Chua Thông Minh (2 Khu Vực — IoT & AI)

![ESP32-CAM](https://img.shields.io/badge/Hardware-ESP32--CAM%20OV3660-blue?style=flat-square)
![FastAPI](https://img.shields.io/badge/Backend-FastAPI%20%2B%20SQLite-009688?style=flat-square)
![TensorFlow](https://img.shields.io/badge/AI-Keras%20CNN-FF6F00?style=flat-square)
![Course](https://img.shields.io/badge/Course-IoT%20%26%20Applications%20(PTIT)-1B365D?style=flat-square)

Hệ thống IoT kết hợp Trí tuệ nhân tạo (AI) giám sát giai đoạn sinh trưởng cây cà chua và **điều tiết tưới tự động độc lập cho 2 khu vực canh tác** chỉ bằng **01 máy bơm tổng** và **01 van điện từ 3 chiều 12V**.

---

##Tính năng nổi bật

- **Phân loại giai đoạn sinh trưởng bằng AI ngay từ ảnh đầu tiên:** Sử dụng mô hình Keras (`tomato_best.keras`, đầu vào `224×224 RGB`) tự động nhận diện 3 giai đoạn và đồng bộ ngưỡng độ ẩm mục tiêu xuống ESP32-CAM:
  - **Cây con (`seedling`):** Ngưỡng độ ẩm **65%**
  - **Ra hoa (`flowering`):** Ngưỡng độ ẩm **70%**
  - **Ra quả (`fruiting`):** Ngưỡng độ ẩm **75%**
- **Tưới điều tiết tuần tự 2 khu vực bằng 1 bơm + 1 van 3 chiều:**
  - **Khu vực 1 :** Van tắt (không tốn điện giữ cuộn hút), đo bằng cảm biến đất 1.
  - **Khu vực 2 :** Van cấp nguồn `12V`, đo bằng cảm biến đất 2.
  - Tự động ưu tiên tưới Khu 1 trước, sau đó chuyển van sang Khu 2 nếu cả 2 khu cùng khô.
- **Bảo vệ phần cứng & chống tưới nhầm:**
  - Lọc nhiễu cảm biến `HW-080` theo cơ chế **lấy đa số 5 mẫu liên tiếp (20 ms)** và kiểm tra điều kiện kép (`soil_dry == true` và độ ẩm < ngưỡng).
  - **Trễ an toàn thủy lực `350 ms`** giữa thao tác chuyển van và đóng/ngắt bơm để tránh sốc áp đường ống.
  - Chống dòng rò Relay 5V trên `GPIO 14` và dập xung áp ngược cuộn hút van 12V bằng Diode `1N4007`.
- **Web Dashboard trực quan:** Giám sát ảnh `OV3660`, giai đoạn AI, độ ẩm 2 khu vực, trạng thái Bơm/Van, tích hợp **2 nút tưới thủ công 10 giây riêng từng luống**, chức năng thay ảnh kiểm thử AI và bảng lịch sử phân trang.
- **Hoạt động độc lập khi mất mạng (Offline Queue):** Lưu đệm tối đa **12 bản ghi** (tương đương 24 giờ mất mạng) kèm ảnh JPEG vào `PSRAM`, tiếp tục tự động tưới theo ngưỡng AI gần nhất và tự đồng bộ bù khi có Wi-Fi trở lại.

---

## 🏗️ Kiến trúc hệ thống (4 tầng)

```text
┌───────────────────────────┐     ┌───────────────────────────┐     ┌───────────────────────────┐     ┌───────────────────────────┐
│     TẦNG 1: THIẾT BỊ      │     │    TẦNG 2: XỬ LÝ BIÊN     │     │      TẦNG 3: MÁY CHỦ      │     │     TẦNG 4: ỨNG DỤNG      │
├───────────────────────────┤     ├───────────────────────────┤     ├───────────────────────────┤     ├───────────────────────────┤
│ • Camera OV3660           │     │ ESP32-CAM-MB (PSRAM)      │     │ FastAPI (Port 3000)       │     │ Web Dashboard (HTML/JS)   │
│ • Ẩm đất Khu 1            │ ──► │                           │ ◄─► │ • Mô hình nhận diện giai  │ ◄─► │                           │
│ • Ẩm đất Khu 2            │GPIO │                           │Wi-Fi│ đoan                      │REST │                           │
│ • Relay Bơm               │     │                           │HTTP │ • SQLite 2 khu vực        │JSON │                           │
│ • Relay Van               │     │                           │     │ • Đồng bộ giờ UTC+7       │     │                           │
│ • Van 3 chiều             │     │                           │     │                           │     │                           │
└───────────────────────────┘     └───────────────────────────┘     └───────────────────────────┘     └───────────────────────────┘
```

---

##Sơ đồ đấu nối phần cứng

| Thiết bị / Linh kiện | Chân trên linh kiện | Nối tới ESP32-CAM / Nguồn | Ghi chú kỹ thuật |
| :--- | :--- | :--- | :--- |
| **Cảm biến đất Khu 1 (`HW-080`)** | `VCC` / `GND` / `DO` | `3V3` / `GND` / **`GPIO 13`** | Đo độ ẩm Khu 1 (cổng `NO`): `HIGH` = Khô (35%), `LOW` = Ẩm (80%) |
| **Cảm biến đất Khu 2 (`HW-080`)** | `VCC` / `GND` / `DO` | `3V3` / `GND` / **`GPIO 15`** | Đo độ ẩm Khu 2 (cổng `NC`); không gây xung đột nạp code USB |
| **Relay 5V Bơm tổng (Kích L)** | `VCC` / `GND` / `IN` | `5V` / `GND` / `1N4007` → **`GPIO 14`** | Bật = `LOW`; Tắt = `INPUT` thả nổi kết hợp Diode `1N4007` (vạch bạc về ESP32) |
| **Relay 5V Van 3 chiều (Kích H)** | `DC+` / `DC-` / `IN` | `5V` / `GND` / **`GPIO 12`** | Gạt jumper sang mức **H**: `LOW` = cổng `NO`, `HIGH` = cổng `NC` |
| **Van điện từ 3 chiều 12V (`CJWV16-2A12A`)** | Dây đỏ (`+`) / Dây đen (`-`) | Chân `NO` Relay van / Cực âm `-12V` | Chân `COM` Relay nối `+12V`; mắc song song Diode `1N4007` tại 2 đầu dây van |

---

##Cơ chế tưới điều tiết

1. **Chế độ Tự động (`MODE_AUTO`):**
   - Kích hoạt theo chu kỳ định kỳ **2 giờ/lần** hoặc khi người dùng bấm **Kiểm tra ảnh & cảm biến ngay**.
   - Nếu cả 2 khu đều ẩm (`80%`), hệ thống giữ trạng thái `NO_WATER` và không bật bơm.
   - Nếu có khu khô, ưu tiên tưới **Khu 1 ** trước; ngay khi Khu 1 xong, bơm tắt `350 ms` để van chuyển sang cổng **`NC`** rồi tiếp tục tưới **Khu 2**.
   - Mỗi nhịp bơm kéo dài **5 giây**, nghỉ ngấm **5 giây** để đo lại cảm biến, tối đa **3 nhịp/khu vực**.
2. **Chế độ Thủ công:**
   - Điều khiển riêng từng luống qua nút **Tưới Khu 1** hoặc **Tưới Khu 2** đặt ngay trong 2 thẻ độ ẩm trên Dashboard.
   - Mỗi nhịp bơm kéo dài **10 giây** (nghỉ 5 giây, tối đa 3 nhịp; nếu khu chọn vốn đã đủ ẩm thì chỉ chạy **1 nhịp đơn 10 giây** rồi tự tắt).
   - Khi một luống đang chạy, nút của luống đó chuyển sang màu đỏ (**Dừng tưới**) và tạm khóa nút luống còn lại để tránh gửi lệnh chồng chéo.
---

##Cấu trúc thư mục

```text
btl-iot-giam-sat-va-tuoi-ca-chua-thong-minh-v2/
├── scrip_esp32-cam.ino          # Firmware ESP32-CAM (OV3660, 2 khu vực, lọc nhiễu, Offline Queue)
├── main.py                      # Backend FastAPI, mô hình AI Keras & CSDL SQLite
├── index.html                   # Giao diện Web Dashboard (2 nút tưới riêng 10s theo luống)
├── tomato_best.keras            # Mô hình AI phân loại 3 giai đoạn cà chua
├── tomato_history_2zones.db     # CSDL SQLite tự động khởi tạo khi chạy server
├── uploads/                     # Thư mục lưu trữ ảnh lịch sử từ ESP32-CAM
└── README.md                    # Tài liệu hướng dẫn dự án
```

---

## Hướng dẫn cài đặt & chạy hệ thống

### 1. Cài đặt và khởi chạy Backend (Laptop / Server)

Yêu cầu **Python 3.9+** và đã có sẵn file mô hình `tomato_best.keras` trong thư mục dự án:

```bash
git clone https://github.com/ttunnes/btl-iot-giam-sat-va-tuoi-ca-chua-thong-minh-v2.git
cd btl-iot-giam-sat-va-tuoi-ca-chua-thong-minh-v2

pip install fastapi uvicorn requests pillow numpy tensorflow python-multipart
python main.py
```

Server khởi chạy tại `http://0.0.0.0:3000`. Mở trình duyệt truy cập Web Dashboard tại: **`http://127.0.0.1:3000`**.

### 2. Nạp Firmware cho ESP32-CAM

1. Mở file `scrip_esp32-cam.ino` bằng **Arduino IDE** (đã cài gói board `esp32`).
2. Cập nhật thông tin Wi-Fi Hotspot và IP máy chủ trong **Mục 1**:
   ```cpp
   const char* ssid       = "TEN_WIFI_CUA_BAN";
   const char* password   = "MAT_KHAU_WIFI";
   const char* serverHost = "192.168.137.1"; // IP máy tính chạy FastAPI
   const int   serverPort = 3000;
   ```
3. Chọn Board **`AI Thinker ESP32-CAM`**, nạp code và mở **Serial Monitor (`115200 baud`)**.
4. Nhấn nút **RST** trên mạch để xác nhận kết nối Wi-Fi thành công và in ra dòng `Da dang ky IP len Server`.

---

## Danh sách REST API chính

| Method | Endpoint | Mô tả |
| :--- | :--- | :--- |
| `POST` | `/api/device/register` | ESP32-CAM đăng ký IP nội bộ và nhận mốc thời gian thực (`server_epoch`) |
| `POST` | `/api/analyze` | Nhận ảnh định kỳ + cảm biến 2 khu, chạy AI và trả quyết định `WATER_NOW` / `NO_WATER` |
| `POST` | `/api/device/watering-done` | Nhận kết quả chốt phiên tưới từ ESP32-CAM và cập nhật vào lịch sử |
| `POST` | `/api/control/check` | Chụp ảnh, đọc 2 cảm biến tức thời, chạy AI và tự kích hoạt tưới nếu có khu khô |
| `POST` | `/api/control/pump/on?zone=1\|2` | Bật tưới thủ công 10 giây cho riêng Khu vực 1 (`NO`) hoặc Khu vực 2 (`NC`) |
| `POST` | `/api/control/pump/off` | Ngắt bơm khẩn cấp và đưa van 3 chiều về vị trí nghỉ (`NO`) |
| `POST` | `/api/control/replace-image` | Tải ảnh thủ công để kiểm thử mô hình AI và đồng bộ ngưỡng xuống ESP32 |
| `GET` | `/api/status` | Lấy trạng thái thời gian thực của toàn hệ thống |
| `GET` | `/api/history?page=1&limit=10` | Lấy danh sách lịch sử hoạt động & tưới tiêu phân trang |

---

## Lưu ý khi kiểm thử & khắc phục sự cố

- **Lỗi sụt áp (`Brownout detector was triggered`):** Sử dụng cáp USB ngắn, lõi to hoặc nguồn ngoài `5V–2A` cấp vào chân `5V/GND` của ESP32-CAM; có thể lắp thêm tụ hóa `470µF` song song nguồn `5V–GND` để giữ áp ổn định khi Camera chụp ảnh.
- **Không dùng `GPIO 2` cho cảm biến đất:** Chân `GPIO 2` ảnh hưởng đến chế độ nạp firmware của ESP32-CAM; luôn đấu cảm biến đất Khu 2 vào **`GPIO 15`** như bảng sơ đồ.
- **Kiểm tra trạng thái cảm biến nhanh:** Quan sát Serial Monitor (`115200 baud`) khi bấm kiểm tra trên Web — log `[SENSORS] IO13(Khu1)=... | IO15(Khu2)=...` sẽ hiển thị chính xác trạng thái khô/ẩm đã qua lọc nhiễu.

---

## Tác giả

- **Bùi Trần Thanh Tùng** — Mã SV: `B23DCCN896` — [@ttunnes](https://github.com/ttunnes)
- **Đơn vị:** Học viện Công nghệ Bưu chính Viễn thông (PTIT) — Môn học: **IoT và Ứng dụng**

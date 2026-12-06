#Hệ Thống Giám Sát & Tưới Cà Chua Thông Minh (2 Khu Vực — IoT & AI)

![ESP32-CAM](https://img.shields.io/badge/Hardware-ESP32--CAM%20OV3660-blue?style=flat-square)
![FastAPI](https://img.shields.io/badge/Backend-FastAPI%20%2B%20SQLite-009688?style=flat-square)
![TensorFlow](https://img.shields.io/badge/AI-Keras%20CNN-FF6F00?style=flat-square)
![License](https://img.shields.io/badge/Course-IoT%20%26%20Applications-1B365D?style=flat-square)

Hệ thống IoT kết hợp Trí tuệ nhân tạo (AI) giám sát sinh trưởng cây cà chua và **điều tiết tưới tự động độc lập cho 2 khu vực canh tác** chỉ bằng **01 máy bơm tổng** và **01 van điện từ 3 chiều 12V (`COM` – `NO` – `NC`)**.

Dự án được mở rộng từ phiên bản nền tảng 1 khu vực (môn **IoT và Ứng dụng — PTIT**), tối ưu hóa đấu nối GPIO trực tiếp trên `ESP32-CAM`, loại bỏ cảm biến siêu âm để giải phóng tài nguyên chân sạch, nhận diện giai đoạn sinh trưởng bằng AI ngay từ ảnh đầu tiên và điều khiển tưới riêng biệt từng luống trên Web Dashboard.

---

##Tính năng nổi bật

- **Phân loại giai đoạn sinh trưởng bằng AI ngay từ ảnh đầu tiên:** Sử dụng mô hình Keras (`tomato_best.keras`, 224×224 RGB) tự động nhận diện 3 giai đoạn và đồng bộ ngưỡng độ ẩm mục tiêu xuống ESP32-CAM:
  - **Cây con (`seedling`):** Ngưỡng độ ẩm **65%**
  - **Ra hoa (`flowering`):** Ngưỡng độ ẩm **70%**
  - **Ra quả (`fruiting`):** Ngưỡng độ ẩm **75%**
- **Tưới điều tiết tuần tự 2 khu vực bằng 1 bơm + 1 van 3 chiều:**
  - **Khu vực 1 (Cổng `NO` — Thường mở):** Van tắt (không tốn điện giữ cuộn hút), đo bằng cảm biến đất 1 (`GPIO 13`).
  - **Khu vực 2 (Cổng `NC` — Thường đóng):** Van cấp nguồn `12V`, đo bằng cảm biến đất 2 (`GPIO 15`).
  - Tự động ưu tiên tưới Khu 1 trước, sau đó chuyển van sang Khu 2 nếu cả 2 khu cùng khô.
- **Bảo vệ phần cứng & chống tưới nhầm:**
  - Lọc nhiễu cảm biến `HW-080` theo cơ chế **lấy đa số 5 mẫu liên tiếp (20 ms)** và kiểm tra điều kiện kép (`soil_dry == true` và độ ẩm < ngưỡng).
  - **Trễ an toàn thủy lực `350 ms`** giữa thao tác chuyển van và đóng/ngắt bơm.
  - Chống dòng rò Relay 5V trên `GPIO 14` và dập xung ngược cuộn hút van 12V bằng Diode `1N4007`.
- **Web Dashboard trực quan:** Giám sát ảnh `OV3660`, giai đoạn AI, độ ẩm 2 khu vực, trạng thái Bơm/Van, tích hợp **2 nút tưới thủ công 10 giây riêng từng luống**, chức năng thay ảnh kiểm thử AI và bảng lịch sử phân trang.
- **Hoạt động độc lập khi mất mạng (Offline Queue):** Lưu đệm tối đa **12 bản ghi** (24 giờ mất mạng) kèm ảnh JPEG vào `PSRAM`, tiếp tục tự động tưới theo ngưỡng AI gần nhất và tự đồng bộ bù khi có Wi-Fi trở lại.

---

##Kiến trúc hệ thống (4 tầng)

```text
[Tầng 1: Thiết bị]          [Tầng 2: Xử lý biên]         [Tầng 3: Máy chủ]           [Tầng 4: Ứng dụng]
• Camera OV3660       ───►  ESP32-CAM-MB (PSRAM)   ◄──►  FastAPI (:3000)       ◄──►  Web Dashboard
• 2x HW-080 (IO13,15)       • Lọc nhiễu 5 mẫu            • AI Keras (.keras)         • Ảnh mới nhất
• Relay Bơm (IO14, L)       • Máy trạng thái 2 khu       • SQLite 2 khu vực          • 2 nút tưới 10s
• Relay Van (IO12, H)       • Trễ thủy lực 350ms         • Đồng bộ UTC+7             • Trạng thái Bơm/Van
• Van 3 chiều 12V           • Hàng đợi Offline (12)      • REST API                  • Lịch sử phân trang

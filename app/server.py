import uvicorn

# ================= CẤU HÌNH SERVER =================
HOST = "0.0.0.0"            # Lắng nghe toàn bộ kết nối trong mạng LAN / Hotspot
PORT = 3000                 # Cổng chạy Backend & Dashboard
HOTSPOT_IP = "192.168.137.1"
RELOAD = False              # Để False khi demo để không nạp lại model best.pt nhiều lần
LOG_LEVEL = "info"

if __name__ == "__main__":
    print("=" * 50)
    print("Smart Tomato Care Server dang khoi dong...")
    print(f"- Tren Laptop:  http://localhost:{PORT}")
    print(f"- Tren Hotspot: http://{HOTSPOT_IP}:{PORT}")
    print("=" * 50)

    uvicorn.run(
        "main:app",
        host=HOST,
        port=PORT,
        reload=RELOAD,
        log_level=LOG_LEVEL,
    )
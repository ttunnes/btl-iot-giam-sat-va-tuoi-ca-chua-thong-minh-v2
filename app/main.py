import io
import sqlite3
import time
from contextlib import closing, contextmanager
from datetime import datetime
from pathlib import Path
from typing import Any, Dict, Iterator, Optional

import numpy as np
import requests
import uvicorn
from fastapi import FastAPI, File, Form, HTTPException, Query, UploadFile
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import FileResponse
from fastapi.staticfiles import StaticFiles
from PIL import Image
from pydantic import BaseModel

try:
    if __package__:
        from . import mobile_events
    else:
        import mobile_events
except Exception:
    mobile_events = None

# ================= 1. CẤU HÌNH ĐƯỜNG DẪN & MÔ HÌNH AI =================
BASE_DIR = Path(__file__).resolve().parent
UPLOAD_DIR = BASE_DIR / "uploads"
LATEST_IMG_PATH = BASE_DIR / "latest.jpg"
DB_PATH = BASE_DIR / "tomato_history_2zones.db"
MODEL_PATH = BASE_DIR / "tomato_best.keras"

UPLOAD_DIR.mkdir(parents=True, exist_ok=True)

CLASS_NAMES = ["flowering", "fruiting", "seedling"]

TARGET_MOISTURE_MAP = {
    "seedling": 65,
    "flowering": 70,
    "fruiting": 75,
    "unknown": 65,
}

ai_model = None
MODEL_IMG_SIZE = (224, 224)

try:
    import tensorflow as tf

    if MODEL_PATH.exists():
        ai_model = tf.keras.models.load_model(MODEL_PATH)
        input_shape = ai_model.input_shape
        if isinstance(input_shape, tuple) and len(input_shape) >= 3 and input_shape[1] and input_shape[2]:
            MODEL_IMG_SIZE = (int(input_shape[1]), int(input_shape[2]))
        print(f"[AI] Da tai model thanh cong: {MODEL_PATH.name} | Input size: {MODEL_IMG_SIZE}")
    else:
        print(f"[AI] Khong tim thay file model tai {MODEL_PATH}")
except Exception as e:
    print(f"[AI] Loi khi tai model Keras: {e}")


# ================= 2. KHỞI TẠO FASTAPI & CORS =================
app = FastAPI(title="Smart Tomato 2-Zone IoT Server")

app.add_middleware(
    CORSMiddleware,
    allow_origins=["*"],
    allow_credentials=True,
    allow_methods=["*"],
    allow_headers=["*"],
)

app.mount("/uploads", StaticFiles(directory=str(UPLOAD_DIR)), name="uploads")


# ================= 3. DATABASE SQLITE =================
def now_str() -> str:
    return datetime.now().strftime("%Y-%m-%d %H:%M:%S")


@contextmanager
def get_db_conn() -> Iterator[sqlite3.Connection]:
    with closing(sqlite3.connect(DB_PATH)) as conn, conn:
        conn.row_factory = sqlite3.Row
        yield conn


def init_db() -> None:
    with get_db_conn() as conn:
        conn.execute(
            """
            CREATE TABLE IF NOT EXISTS history (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                timestamp TEXT NOT NULL,
                image_url TEXT,
                stage TEXT DEFAULT 'seedling',
                confidence REAL DEFAULT 0.0,
                target_moisture INTEGER DEFAULT 65,
                soil1_dry INTEGER DEFAULT 0,
                soil1_percent INTEGER DEFAULT 80,
                soil2_dry INTEGER DEFAULT 0,
                soil2_percent INTEGER DEFAULT 80,
                active_zone INTEGER DEFAULT 0,
                valve_on INTEGER DEFAULT 0,
                pump_on INTEGER DEFAULT 0,
                action TEXT DEFAULT 'NO_WATER',
                note TEXT DEFAULT ''
            )
            """
        )
        if mobile_events:
            try:
                mobile_events.initialize(conn)
            except Exception:
                pass
        conn.commit()


def _notify_mobile(conn: sqlite3.Connection, record: Dict[str, Any], mobile_kind: Optional[str]) -> None:
    if not mobile_events or not mobile_kind:
        return
    try:
        compat_record = {
            **record,
            "soil_dry": bool(record.get("soil1_dry") or record.get("soil2_dry")),
            "soil_percent": min(int(record.get("soil1_percent", 80)), int(record.get("soil2_percent", 80))),
            "water_distance_cm": -1.0,
            "water_percent": 100,
            "water_low": False,
        }
        mobile_events.record_sample(conn, compat_record, mobile_kind)
    except Exception:
        pass


def insert_history(record: Dict[str, Any], mobile_kind: Optional[str] = None) -> int:
    with get_db_conn() as conn:
        cursor = conn.execute(
            """
            INSERT INTO history (
                timestamp, image_url, stage, confidence, target_moisture,
                soil1_dry, soil1_percent, soil2_dry, soil2_percent,
                active_zone, valve_on, pump_on, action, note
            ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
            """,
            (
                record.get("timestamp", now_str()),
                record.get("image_url", ""),
                record.get("stage", "seedling"),
                float(record.get("confidence", 0.0) or 0.0),
                int(record.get("target_moisture", 65)),
                1 if record.get("soil1_dry") else 0,
                int(record.get("soil1_percent", 80)),
                1 if record.get("soil2_dry") else 0,
                int(record.get("soil2_percent", 80)),
                int(record.get("active_zone", 0)),
                1 if record.get("valve_on") else 0,
                1 if record.get("pump_on") else 0,
                record.get("action", "NO_WATER"),
                record.get("note", ""),
            ),
        )
        row_id = int(cursor.lastrowid)
        _notify_mobile(conn, record, mobile_kind)
        conn.commit()
        return row_id


def update_auto_watering_history(
    record: Dict[str, Any],
    target_id: Optional[int] = None,
    mobile_kind: Optional[str] = None,
) -> bool:
    with get_db_conn() as conn:
        row_id = target_id
        if row_id is not None:
            row = conn.execute("SELECT id FROM history WHERE id = ?", (row_id,)).fetchone()
            if not row:
                row_id = None

        if row_id is None:
            row = conn.execute(
                "SELECT id, action FROM history ORDER BY timestamp DESC, id DESC LIMIT 1"
            ).fetchone()
            if row and row["action"] == "WATER_NOW":
                row_id = int(row["id"])

        if row_id is None:
            return False

        conn.execute(
            """
            UPDATE history
            SET soil1_dry = ?, soil1_percent = ?, soil2_dry = ?, soil2_percent = ?,
                active_zone = ?, valve_on = ?, pump_on = ?, action = ?, note = ?
            WHERE id = ?
            """,
            (
                1 if record.get("soil1_dry") else 0,
                int(record.get("soil1_percent", 80)),
                1 if record.get("soil2_dry") else 0,
                int(record.get("soil2_percent", 80)),
                int(record.get("active_zone", 0)),
                1 if record.get("valve_on") else 0,
                1 if record.get("pump_on") else 0,
                record.get("action", "AUTO_TARGET_REACHED"),
                record.get("note", ""),
                row_id,
            ),
        )
        _notify_mobile(conn, record, mobile_kind)
        conn.commit()
        return True


def update_latest_history_image(
    image_url: str,
    stage: str,
    confidence: float,
    target_moisture: int,
    note: str = "Đã ghi đè ảnh demo thủ công",
) -> bool:
    with get_db_conn() as conn:
        row = conn.execute("SELECT id FROM history ORDER BY timestamp DESC, id DESC LIMIT 1").fetchone()
        if not row:
            return False
        conn.execute(
            """
            UPDATE history
            SET image_url = ?, stage = ?, confidence = ?, target_moisture = ?, note = ?
            WHERE id = ?
            """,
            (image_url, stage, confidence, target_moisture, note, row["id"]),
        )
        conn.commit()
        return True


# ================= 4. TRẠNG THÁI HỆ THỐNG HIỆN TẠI =================
device_ip: Optional[str] = None
active_auto_history_id: Optional[int] = None

latest_state: Dict[str, Any] = {
    "timestamp": "",
    "image_url": "/latest.jpg" if LATEST_IMG_PATH.exists() else "",
    "stage": "seedling",
    "confidence": 0.0,
    "target_moisture": 65,
    "soil1_dry": False,
    "soil1_percent": 80,
    "soil2_dry": False,
    "soil2_percent": 80,
    "active_zone": 0,
    "valve_on": False,
    "pump_on": False,
    "auto_locked": False,
    "action": "NO_WATER",
    "device_ip": None,
}


def get_target_moisture(stage: str) -> int:
    return TARGET_MOISTURE_MAP.get((stage or "seedling").lower(), 65)


def load_latest_state_from_db() -> None:
    with get_db_conn() as conn:
        row = conn.execute("SELECT * FROM history ORDER BY timestamp DESC, id DESC LIMIT 1").fetchone()
    if row:
        latest_state.update(
            {
                "timestamp": row["timestamp"],
                "image_url": row["image_url"] or ("/latest.jpg" if LATEST_IMG_PATH.exists() else ""),
                "stage": row["stage"] or "seedling",
                "confidence": float(row["confidence"] or 0.0),
                "target_moisture": int(row["target_moisture"] or get_target_moisture(row["stage"])),
                "soil1_dry": bool(row["soil1_dry"]),
                "soil1_percent": int(row["soil1_percent"] if row["soil1_percent"] is not None else 80),
                "soil2_dry": bool(row["soil2_dry"]),
                "soil2_percent": int(row["soil2_percent"] if row["soil2_percent"] is not None else 80),
                "active_zone": 0,
                "valve_on": False,
                "pump_on": False,
                "action": row["action"] or "NO_WATER",
            }
        )


def save_image_bytes(image_bytes: bytes, update_latest: bool = True) -> str:
    filename = datetime.now().strftime("%Y%m%d_%H%M%S_%f")[:-3] + ".jpg"
    file_path = UPLOAD_DIR / filename
    with open(file_path, "wb") as f:
        f.write(image_bytes)
    if update_latest:
        with open(LATEST_IMG_PATH, "wb") as f:
            f.write(image_bytes)
    return f"/uploads/{filename}"


def predict_stage(image_bytes: bytes) -> tuple[str, float]:
    """Dùng mô hình AI phân loại trực tiếp giai đoạn ngay từ ảnh đầu tiên (không ép về unknown)."""
    if ai_model is None:
        return "seedling", 0.0
    try:
        img = Image.open(io.BytesIO(image_bytes)).convert("RGB").resize(MODEL_IMG_SIZE)
        arr = np.array(img, dtype=np.float32)
        batch = np.expand_dims(arr, axis=0)
        preds = ai_model.predict(batch, verbose=0)[0]
        idx = int(np.argmax(preds))
        conf = float(preds[idx]) * 100.0
        if idx >= len(CLASS_NAMES):
            return "seedling", round(conf, 1)
        return CLASS_NAMES[idx], round(conf, 1)
    except Exception as e:
        print(f"[AI] Loi phan loai anh: {e}")
        return "seedling", 0.0


def sync_stage_to_esp32(stage: str) -> None:
    if not device_ip:
        return
    try:
        requests.post(f"http://{device_ip}/stage", data={"stage": stage}, timeout=4)
    except Exception as e:
        print(f"[ESP32] Khong dong bo duoc giai doan xuong ESP32: {e}")


def require_device_ip() -> str:
    if not device_ip:
        raise HTTPException(
            status_code=503,
            detail="ESP32-CAM chưa kết nối hoặc chưa đăng ký IP với Server!",
        )
    return device_ip


init_db()
load_latest_state_from_db()


# ================= 5. SCHEMA DỮ LIỆU TỪ ESP32-CAM =================
class RegisterPayload(BaseModel):
    ip: str


class WateringDonePayload(BaseModel):
    mode: str = "AUTO"
    reason: str = "AUTO_TARGET_REACHED"
    stage: str = "seedling"
    target_moisture: int = 65
    soil1_dry: bool = False
    soil1_percent: int = 80
    soil2_dry: bool = False
    soil2_percent: int = 80
    active_zone: int = 0
    finished_zone: int = 0
    valve_on: bool = False
    pump_on: bool = False
    cycles_done: int = 0
    auto_locked: bool = False


# ================= 6. ENDPOINT PHỤC VỤ GIAO DIỆN & ẢNH =================
@app.get("/")
def serve_index():
    index_path = BASE_DIR / "index.html"
    if not index_path.exists():
        raise HTTPException(status_code=404, detail="Không tìm thấy index.html")
    return FileResponse(index_path)


@app.get("/latest.jpg")
def serve_latest_image():
    if not LATEST_IMG_PATH.exists():
        raise HTTPException(status_code=404, detail="Chưa có ảnh mới nhất")
    return FileResponse(LATEST_IMG_PATH, media_type="image/jpeg")


@app.get("/api/status")
def get_status():
    return {**latest_state, "device_ip": device_ip}


@app.get("/api/mobile/events")
def mobile_notification_feed(after: Optional[int] = Query(None, ge=0), generation: str = ""):
    if not mobile_events:
        return {"events": [], "latest_id": 0}
    with get_db_conn() as conn:
        return mobile_events.get_events(conn, after, generation)


@app.get("/api/history")
def get_history(page: int = Query(1, ge=1), limit: int = Query(10, ge=1, le=100)):
    offset = (page - 1) * limit
    with get_db_conn() as conn:
        total = conn.execute("SELECT COUNT(*) FROM history").fetchone()[0]
        rows = conn.execute(
            "SELECT * FROM history ORDER BY timestamp DESC, id DESC LIMIT ? OFFSET ?",
            (limit, offset),
        ).fetchall()

    items = [
        {
            "id": r["id"],
            "timestamp": r["timestamp"],
            "image_url": r["image_url"],
            "stage": r["stage"],
            "confidence": r["confidence"],
            "target_moisture": r["target_moisture"],
            "soil1_dry": bool(r["soil1_dry"]),
            "soil1_percent": r["soil1_percent"],
            "soil2_dry": bool(r["soil2_dry"]),
            "soil2_percent": r["soil2_percent"],
            "active_zone": r["active_zone"],
            "valve_on": bool(r["valve_on"]),
            "pump_on": bool(r["pump_on"]),
            "action": r["action"],
            "note": r["note"],
        }
        for r in rows
    ]
    total_pages = max(1, (total + limit - 1) // limit)
    return {
        "items": items,
        "page": page,
        "limit": limit,
        "total": total,
        "total_pages": total_pages,
    }


# ================= 7. ENDPOINT GIAO TIẾP VỚI ESP32-CAM =================
@app.post("/api/device/register")
def register_device(payload: RegisterPayload):
    global device_ip
    device_ip = payload.ip.strip()
    latest_state["device_ip"] = device_ip
    print(f"[ESP32] Da dang ky IP: {device_ip}")
    return {"status": "ok", "ip": device_ip, "server_epoch": int(time.time())}


@app.post("/api/analyze")
def analyze_from_esp32(
    soil1_dry: int = Form(...),
    soil1_percent: Optional[int] = Form(None),
    soil2_dry: int = Form(0),
    soil2_percent: Optional[int] = Form(None),
    pump_on: int = Form(0),
    active_zone: int = Form(0),
    recorded_at: Optional[str] = Form(None),
    is_offline_sync: int = Form(0),
    image: UploadFile = File(...),
):
    global active_auto_history_id
    img_bytes = image.file.read()
    is_sync = bool(is_offline_sync)
    image_url = save_image_bytes(img_bytes, update_latest=not is_sync)

    # Dùng AI nhận diện giai đoạn trực tiếp ngay từ lần gửi đầu tiên
    stage, confidence = predict_stage(img_bytes)
    target_moisture = get_target_moisture(stage)

    s1_dry = bool(soil1_dry)
    s1_pct = 35 if s1_dry else 80
    s2_dry = bool(soil2_dry)
    s2_pct = 35 if s2_dry else 80
    ts = recorded_at.strip() if (recorded_at and recorded_at.strip()) else now_str()

    # Chỉ tưới khi cảm biến thực sự báo KHÔ và độ ẩm thấp hơn ngưỡng
    need1 = s1_dry and (s1_pct < target_moisture)
    need2 = s2_dry and (s2_pct < target_moisture)
    need_water = need1 or need2
    action = "WATER_NOW" if need_water else "NO_WATER"

    if not is_sync and need_water:
        zone_now = 1 if need1 else 2
        valve_now = (zone_now == 2)
        pump_now = True
    else:
        zone_now = active_zone if bool(pump_on) else 0
        valve_now = (zone_now == 2)
        pump_now = bool(pump_on)

    record = {
        "timestamp": ts,
        "image_url": image_url,
        "stage": stage,
        "confidence": confidence,
        "target_moisture": target_moisture,
        "soil1_dry": s1_dry,
        "soil1_percent": s1_pct,
        "soil2_dry": s2_dry,
        "soil2_percent": s2_pct,
        "active_zone": zone_now,
        "valve_on": valve_now,
        "pump_on": pump_now,
        "action": action,
    }

    if is_sync:
        insert_history({**record, "note": "Đồng bộ dữ liệu định kỳ lúc mất mạng"}, "synced_report")
        return {
            "stage": stage,
            "confidence": confidence,
            "target_moisture": target_moisture,
            "action": "SYNCED",
        }

    latest_state.update(record)
    row_id = insert_history({**record, "note": "Báo cáo định kỳ từ ESP32-CAM"}, "report")
    active_auto_history_id = row_id if action == "WATER_NOW" else None
    return {
        "stage": stage,
        "confidence": confidence,
        "target_moisture": target_moisture,
        "action": action,
    }


@app.post("/api/device/watering-done")
def receive_watering_done(payload: WateringDonePayload):
    global active_auto_history_id
    ts = now_str()
    stage = (payload.stage or latest_state["stage"] or "seedling").lower()
    target_moisture = payload.target_moisture or get_target_moisture(stage)

    s1_dry = bool(payload.soil1_dry)
    s1_pct = 35 if s1_dry else 80
    s2_dry = bool(payload.soil2_dry)
    s2_pct = 35 if s2_dry else 80

    latest_state.update(
        {
            "timestamp": ts,
            "stage": stage,
            "target_moisture": target_moisture,
            "soil1_dry": s1_dry,
            "soil1_percent": s1_pct,
            "soil2_dry": s2_dry,
            "soil2_percent": s2_pct,
            "active_zone": 0,
            "valve_on": False,
            "pump_on": False,
            "auto_locked": payload.auto_locked,
            "action": payload.reason,
        }
    )

    done_record = {
        **latest_state,
        "note": f"Hoàn tất tưới ({payload.mode}, {payload.cycles_done} nhịp)",
    }

    if payload.mode.upper() == "AUTO":
        updated = update_auto_watering_history(
            done_record,
            target_id=active_auto_history_id,
            mobile_kind="measurement",
        )
        active_auto_history_id = None
        if not updated:
            insert_history(done_record, "measurement")
    else:
        insert_history(done_record, "measurement")

    print(f"[WATERING DONE] mode={payload.mode} | reason={payload.reason} | Khu1={s1_pct}% | Khu2={s2_pct}%")
    return {"status": "ok"}


# ================= 8. ENDPOINT ĐIỀU KHIỂN TỪ WEB DASHBOARD =================
@app.post("/api/control/check")
def control_check_now():
    global active_auto_history_id
    ip = require_device_ip()
    try:
        img_res = requests.get(f"http://{ip}/capture", timeout=10)
        img_res.raise_for_status()
        sensor_res = requests.get(f"http://{ip}/sensors", timeout=6)
        sensor_res.raise_for_status()
        sensors = sensor_res.json()
    except Exception as e:
        raise HTTPException(status_code=502, detail=f"Không đọc được dữ liệu từ ESP32-CAM: {e}")

    image_url = save_image_bytes(img_res.content)
    # Dùng AI nhận diện giai đoạn trực tiếp ngay khi kiểm tra
    stage, confidence = predict_stage(img_res.content)
    target_moisture = get_target_moisture(stage)
    sync_stage_to_esp32(stage)

    s1_dry = bool(sensors.get("soil1_dry", False))
    s1_pct = 35 if s1_dry else 80
    s2_dry = bool(sensors.get("soil2_dry", False))
    s2_pct = 35 if s2_dry else 80
    pump_on = bool(sensors.get("pump_on", False))
    valve_on = bool(sensors.get("valve_on", False))
    zone_now = int(sensors.get("active_zone", 0))

    # Chỉ kích hoạt tưới khi ít nhất 1 khu vực thực sự KHÔ; nếu cả 2 khu ĐỦ ẨM thì không bật bơm
    need1 = s1_dry and (s1_pct < target_moisture)
    need2 = s2_dry and (s2_pct < target_moisture)
    need_water = need1 or need2
    action = "WATER_NOW" if need_water else "NO_WATER"

    if need_water and not pump_on:
        try:
            auto_res = requests.post(f"http://{ip}/pump/auto", timeout=4)
            if auto_res.ok:
                auto_data = auto_res.json()
                pump_on = bool(auto_data.get("pump_on", False))
                valve_on = bool(auto_data.get("valve_on", False))
                zone_now = int(auto_data.get("active_zone", 0))
        except Exception as e:
            print(f"[ESP32] Khong kich hoat duoc tuoi tu dong: {e}")
    elif not need_water and not pump_on:
        zone_now = 0
        valve_on = False

    ts = now_str()
    latest_state.update(
        {
            "timestamp": ts,
            "image_url": image_url,
            "stage": stage,
            "confidence": confidence,
            "target_moisture": target_moisture,
            "soil1_dry": s1_dry,
            "soil1_percent": s1_pct,
            "soil2_dry": s2_dry,
            "soil2_percent": s2_pct,
            "active_zone": zone_now,
            "valve_on": valve_on,
            "pump_on": pump_on,
            "auto_locked": bool(sensors.get("auto_locked", False)),
            "action": action,
        }
    )
    row_id = insert_history({**latest_state, "note": "Kiểm tra thủ công từ Dashboard"}, "measurement")
    active_auto_history_id = row_id if (action == "WATER_NOW" and pump_on) else None
    return latest_state


@app.post("/api/control/pump/on")
def control_pump_on(zone: int = Query(0, ge=0, le=2)):
    ip = require_device_ip()
    try:
        res = requests.post(f"http://{ip}/pump/on", data={"zone": zone}, timeout=6)
        data = res.json()
    except Exception as e:
        raise HTTPException(status_code=502, detail=f"Không gửi được lệnh bật bơm tới ESP32-CAM: {e}")

    if res.status_code >= 400:
        raise HTTPException(status_code=400, detail=data.get("error", "Không thể bật máy bơm"))

    active_z = int(data.get("active_zone", zone or 1))
    latest_state.update(
        {
            "timestamp": now_str(),
            "pump_on": True,
            "valve_on": bool(data.get("valve_on", active_z == 2)),
            "active_zone": active_z,
            "action": f"MANUAL_ON_Z{active_z}",
            "soil1_percent": data.get("soil1_percent", latest_state["soil1_percent"]),
            "soil2_percent": data.get("soil2_percent", latest_state["soil2_percent"]),
            "stage": data.get("stage", latest_state["stage"]),
            "target_moisture": data.get("target_moisture", latest_state["target_moisture"]),
        }
    )
    return data


@app.post("/api/control/pump/off")
def control_pump_off():
    global active_auto_history_id
    ip = require_device_ip()
    try:
        res = requests.post(f"http://{ip}/pump/off", timeout=6)
        data = res.json()
    except Exception as e:
        raise HTTPException(status_code=502, detail=f"Không gửi được lệnh tắt bơm tới ESP32-CAM: {e}")

    s1_dry = bool(data.get("soil1_dry", latest_state["soil1_dry"]))
    s1_pct = 35 if s1_dry else 80
    s2_dry = bool(data.get("soil2_dry", latest_state["soil2_dry"]))
    s2_pct = 35 if s2_dry else 80

    latest_state.update(
        {
            "timestamp": now_str(),
            "stage": data.get("stage", latest_state["stage"]),
            "target_moisture": data.get("target_moisture", latest_state["target_moisture"]),
            "soil1_dry": s1_dry,
            "soil1_percent": s1_pct,
            "soil2_dry": s2_dry,
            "soil2_percent": s2_pct,
            "active_zone": 0,
            "valve_on": False,
            "pump_on": False,
            "auto_locked": bool(data.get("auto_locked", latest_state["auto_locked"])),
            "action": data.get("reason", "MANUAL_USER_STOP"),
        }
    )
    active_auto_history_id = None
    insert_history({**latest_state, "note": "Tắt bơm thủ công từ Dashboard"}, "measurement")
    return data


@app.post("/api/control/replace-image")
def control_replace_image(image: UploadFile = File(...)):
    img_bytes = image.file.read()
    if not img_bytes:
        raise HTTPException(status_code=400, detail="File ảnh rỗng")

    image_url = save_image_bytes(img_bytes)
    stage, confidence = predict_stage(img_bytes)
    target_moisture = get_target_moisture(stage)

    sync_stage_to_esp32(stage)

    updated = update_latest_history_image(
        image_url=image_url,
        stage=stage,
        confidence=confidence,
        target_moisture=target_moisture,
    )

    latest_state.update(
        {
            "image_url": image_url,
            "stage": stage,
            "confidence": confidence,
            "target_moisture": target_moisture,
        }
    )

    if not updated:
        latest_state["timestamp"] = now_str()
        latest_state["action"] = "NO_WATER"
        insert_history({**latest_state, "note": "Thay ảnh demo thủ công từ Dashboard"})

    return {
        "stage": stage,
        "confidence": confidence,
        "target_moisture": target_moisture,
        "image_url": image_url,
        "overwritten": updated,
    }


if __name__ == "__main__":
    uvicorn.run(app, host="0.0.0.0", port=3000, access_log=False)

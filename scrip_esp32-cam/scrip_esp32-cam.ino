#include <WiFi.h>
#include <WebServer.h>
#include <time.h>
#include <sys/time.h>
#include "esp_camera.h"

// ================= 1. CẤU HÌNH HOTSPOT LAPTOP & SERVER =================
const char* ssid       = "TEN_HOSTPOT_CUA_BAN";
const char* password   = "MAT_KHAU_CUA_BAN";
const char* serverHost = "192.168.137.1";
const int   serverPort = 3000;

// ================= 2. CẤU HÌNH CHÂN PHẦN CỨNG TRỰC TIẾP =================
#define SOIL1_DO_PIN    13    // Cảm biến đất Khu 1 (đầu NO của van)
#define SOIL2_DO_PIN    15    // Cảm biến đất Khu 2 (đầu NC của van - chân ECHO cũ)
#define RELAY_PUMP_PIN  14    // Relay 5V Bơm tổng (Active LOW + diode 1N4007)
#define RELAY_VALVE_PIN 12    // Relay 5V Van 3 chiều (kích mức H: LOW=NO, HIGH=NC)

// HW-080: Đất KHÔ -> DO xuất mức HIGH (1) | Đất ẨM -> DO xuất mức LOW (0)
#define SOIL_DRY_STATE HIGH

// ================= 3. NGƯỠNG ĐỘ ẨM & THỜI GIAN ĐIỀU TIẾT =================
const unsigned long AUTO_INTERVAL_MS    = 7200000UL; // Chu kỳ gửi ảnh định kỳ 2 giờ
const unsigned long AUTO_PUMP_TIME_MS   = 5000UL;    // Tưới tự động: 5 giây/nhịp
const unsigned long MANUAL_PUMP_TIME_MS = 10000UL;   // Tưới thủ công: 10 giây/nhịp
const unsigned long SOAK_TIME_MS        = 5000UL;    // Nghỉ 5 giây để nước ngấm & đo lại
const unsigned long VALVE_SETTLE_MS     = 350UL;     // Trễ an toàn 350ms khi chuyển cửa van
const unsigned long WIFI_RETRY_MS       = 5000UL;    // Thử nối lại Wi-Fi mỗi 5 giây khi mất mạng
const int           MAX_WATERING_CYCLES = 3;         // Tối đa 3 nhịp tưới cho mỗi khu vực

int getTargetMoistureForStage(const String& stage) {
  if (stage == "flowering") return 70;
  if (stage == "fruiting")  return 75;
  return 65; // "seedling" và "unknown" dùng ngưỡng cây non (65%)
}

// ================= 4. MÁY TRẠNG THÁI TƯỚI 2 KHU VỰC & HÀNG ĐỢI OFFLINE =================
enum WateringMode  { MODE_NONE, MODE_AUTO, MODE_MANUAL };
enum WateringState { STATE_IDLE, STATE_PUMPING, STATE_SOAKING };

WebServer server(80);

String currentStage      = "seedling";
int    targetMoisturePct = 65;

WateringMode  wateringMode       = MODE_NONE;
WateringState wateringState      = STATE_IDLE;
unsigned long stateStartTime     = 0;
unsigned long pumpDurationMs     = AUTO_PUMP_TIME_MS;
unsigned long lastAutoTime       = 0;
unsigned long lastWifiRetry      = 0;

int  activeZone             = 0;     // 0: Nghỉ | 1: Khu 1 (cửa NO) | 2: Khu 2 (cửa NC)
bool pendingZone2           = false; // Cờ xếp hàng tưới tiếp Khu 2 sau khi xong Khu 1
bool anyZoneFailedMaxCycles = false; // Chỉ true nếu có khu VỪA TƯỚI chạy đủ 3 nhịp mà vẫn khô
int  currentCycle           = 0;
int  maxCycles              = MAX_WATERING_CYCLES;
bool singleShotManual       = false;
bool autoWateringLocked     = false;
bool isPumpOn               = false;
bool isValveOn              = false; // false = van tắt (COM -> NO, Khu 1) | true = van bật (COM -> NC, Khu 2)
bool isRegistered           = false;
bool wifiWasDisconnected    = false;
bool isTimeSynced           = false;

#define MAX_OFFLINE_RECORDS 12 // Lưu tối đa 12 bản ghi định kỳ (24 giờ mất mạng)

struct OfflineRecord {
  char     timestamp[25];
  bool     soil1Dry;
  int      soil1Pct;
  bool     soil2Dry;
  int      soil2Pct;
  bool     pumpOn;
  int      activeZone;
  uint8_t* imgBuf;
  size_t   imgLen;
};

OfflineRecord offlineQueue[MAX_OFFLINE_RECORDS];
int offlineCount = 0;

void syncTimeFromEpoch(long epoch) {
  if (epoch < 1700000000L) return;
  struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
  settimeofday(&tv, nullptr);
  isTimeSynced = true;
}

String getFormattedLocalTime() {
  if (!isTimeSynced) return "";
  time_t nowUtc = time(nullptr);
  time_t nowVN  = nowUtc + 7 * 3600; // Múi giờ Việt Nam (UTC+7)
  struct tm t;
  gmtime_r(&nowVN, &t);
  char buf[25];
  snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
           t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
           t.tm_hour, t.tm_min, t.tm_sec);
  return String(buf);
}

void pushOfflineRecord(bool s1Dry, int s1Pct, bool s2Dry, int s2Pct,
                       bool pumpOn, int zone, const uint8_t* buf, size_t len) {
  if (offlineCount >= MAX_OFFLINE_RECORDS) {
    if (offlineQueue[0].imgBuf) free(offlineQueue[0].imgBuf);
    for (int i = 1; i < offlineCount; i++) {
      offlineQueue[i - 1] = offlineQueue[i];
    }
    offlineCount--;
  }

  OfflineRecord& rec = offlineQueue[offlineCount];
  String ts = getFormattedLocalTime();
  strncpy(rec.timestamp, ts.c_str(), sizeof(rec.timestamp) - 1);
  rec.timestamp[sizeof(rec.timestamp) - 1] = '\0';
  rec.soil1Dry   = s1Dry;
  rec.soil1Pct   = s1Pct;
  rec.soil2Dry   = s2Dry;
  rec.soil2Pct   = s2Pct;
  rec.pumpOn     = pumpOn;
  rec.activeZone = zone;
  rec.imgLen     = len;
  rec.imgBuf     = psramFound() ? (uint8_t*)ps_malloc(len) : (uint8_t*)malloc(len);

  if (rec.imgBuf) {
    memcpy(rec.imgBuf, buf, len);
  } else {
    rec.imgLen = 0;
  }
  offlineCount++;
  Serial.printf("[OFFLINE] Da luu ban ghi #%d vao bo nho (luc %s)\n",
                offlineCount, rec.timestamp);
}

// ================= 5. CHÂN CAMERA AI-THINKER ESP32-CAM =================
#define PWDN_GPIO_NUM     32
#define RESET_GPIO_NUM    -1
#define XCLK_GPIO_NUM      0
#define SIOD_GPIO_NUM     26
#define SIOC_GPIO_NUM     27
#define Y9_GPIO_NUM       35
#define Y8_GPIO_NUM       34
#define Y7_GPIO_NUM       39
#define Y6_GPIO_NUM       36
#define Y5_GPIO_NUM       21
#define Y4_GPIO_NUM       19
#define Y3_GPIO_NUM       18
#define Y2_GPIO_NUM        5
#define VSYNC_GPIO_NUM    25
#define HREF_GPIO_NUM     23
#define PCLK_GPIO_NUM     22

bool initCamera() {
  pinMode(PWDN_GPIO_NUM, OUTPUT);
  digitalWrite(PWDN_GPIO_NUM, HIGH);
  delay(100);
  digitalWrite(PWDN_GPIO_NUM, LOW);
  delay(100);

  camera_config_t config = {};
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer   = LEDC_TIMER_0;
  config.pin_d0       = Y2_GPIO_NUM;
  config.pin_d1       = Y3_GPIO_NUM;
  config.pin_d2       = Y4_GPIO_NUM;
  config.pin_d3       = Y5_GPIO_NUM;
  config.pin_d4       = Y6_GPIO_NUM;
  config.pin_d5       = Y7_GPIO_NUM;
  config.pin_d6       = Y8_GPIO_NUM;
  config.pin_d7       = Y9_GPIO_NUM;
  config.pin_xclk     = XCLK_GPIO_NUM;
  config.pin_pclk     = PCLK_GPIO_NUM;
  config.pin_vsync    = VSYNC_GPIO_NUM;
  config.pin_href     = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn     = PWDN_GPIO_NUM;
  config.pin_reset    = RESET_GPIO_NUM;
  config.xclk_freq_hz = 10000000;
  config.pixel_format = PIXFORMAT_JPEG;

  if (psramFound()) {
    Serial.println("PSRAM: CO");
    config.frame_size   = FRAMESIZE_VGA;
    config.jpeg_quality = 12;
    config.fb_count     = 2;
    config.fb_location  = CAMERA_FB_IN_PSRAM;
    config.grab_mode    = CAMERA_GRAB_LATEST;
  } else {
    Serial.println("PSRAM: KHONG");
    config.frame_size   = FRAMESIZE_QVGA;
    config.jpeg_quality = 16;
    config.fb_count     = 1;
    config.fb_location  = CAMERA_FB_IN_DRAM;
    config.grab_mode    = CAMERA_GRAB_WHEN_EMPTY;
  }

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("Loi khoi tao Camera OV3660: 0x%x\n", err);
    return false;
  }

  sensor_t* s = esp_camera_sensor_get();
  if (s && s->id.PID == OV3660_PID) {
    s->set_vflip(s, 1);
    s->set_brightness(s, 1);
    s->set_saturation(s, -2);
  }
  Serial.println("Khoi tao Camera OV3660 thanh cong!");
  return true;
}

// ================= 6. ĐIỀU KHIỂN VAN 3 CHIỀU, BƠM & ĐỌC CẢM BIẾN CHỐNG NHIỄU =================
// Điều khiển Van 3 chiều qua GPIO 12 (Relay kích mức H):
// valveToZone2 = false -> IO12 = LOW  -> Van ngắt điện -> Nước ra cổng NO (Khu 1)
// valveToZone2 = true  -> IO12 = HIGH -> Van cấp điện  -> Nước ra cổng NC (Khu 2)
void setValveZone2(bool valveToZone2) {
  pinMode(RELAY_VALVE_PIN, OUTPUT);
  digitalWrite(RELAY_VALVE_PIN, valveToZone2 ? HIGH : LOW);
  isValveOn = valveToZone2;
  Serial.println(valveToZone2
    ? ">>> VAN 3 CHIEU: BAT (IO12=HIGH -> Cong NC -> Khu 2)"
    : ">>> VAN 3 CHIEU: TAT (IO12=LOW  -> Cong NO -> Khu 1)");
}

void setPumpPhysical(bool on) {
  if (on) {
    pinMode(RELAY_PUMP_PIN, OUTPUT);
    digitalWrite(RELAY_PUMP_PIN, LOW);
  } else {
    pinMode(RELAY_PUMP_PIN, INPUT); // Thả nổi kết hợp diode 1N4007 để ngắt hoàn toàn
  }
  isPumpOn = on;
  Serial.println(on ? ">>> BOM TONG: BAT (IO14 = LOW)" : ">>> BOM TONG: TAT (IO14 = INPUT)");
}

void activateZoneIrrigation(int zone) {
  bool needZone2 = (zone == 2);
  if (isValveOn != needZone2) {
    if (isPumpOn) {
      setPumpPhysical(false);
      delay(VALVE_SETTLE_MS);
    }
    setValveZone2(needZone2);
    delay(VALVE_SETTLE_MS);
  }
  setPumpPhysical(true);
}

void stopAllActuators() {
  if (isPumpOn) {
    setPumpPhysical(false);
    delay(VALVE_SETTLE_MS);
  }
  if (isValveOn) {
    setValveZone2(false);
  }
}

// Đọc 5 mẫu liên tiếp trong 20ms và lấy theo đa số (>= 3/5) để chống nhiễu xung từ cảm biến HW-080
bool readStableSoilDry(int pin) {
  int dryVotes = 0;
  for (int i = 0; i < 5; i++) {
    if (digitalRead(pin) == SOIL_DRY_STATE) {
      dryVotes++;
    }
    delay(4);
  }
  return (dryVotes >= 3);
}

bool isSoil1Dry() {
  return readStableSoilDry(SOIL1_DO_PIN);
}

int readSoil1MoisturePercent() {
  return isSoil1Dry() ? 35 : 80;
}

bool isSoil2Dry() {
  return readStableSoilDry(SOIL2_DO_PIN);
}

int readSoil2MoisturePercent() {
  return isSoil2Dry() ? 35 : 80;
}

int readZoneMoisturePercent(int zone) {
  return (zone == 2) ? readSoil2MoisturePercent() : readSoil1MoisturePercent();
}

void updateStageLocal(const String& newStage) {
  String s = newStage;
  s.toLowerCase();
  if (s != "seedling" && s != "flowering" && s != "fruiting" && s != "unknown") {
    s = "seedling";
  }
  currentStage      = s;
  targetMoisturePct = getTargetMoistureForStage(currentStage);
  Serial.printf("[STAGE] Cap nhat giai doan: %s -> Nguong do am: %d%%\n",
                currentStage.c_str(), targetMoisturePct);
}

// ================= 7. GIAO TIẾP HTTP LÊN FASTAPI =================
void postJsonToServer(const String& path, const String& payload) {
  if (WiFi.status() != WL_CONNECTED) return;

  WiFiClient client;
  if (!client.connect(serverHost, serverPort)) {
    Serial.println("[HTTP] Khong ket noi duoc Server cho " + path);
    return;
  }

  client.println("POST " + path + " HTTP/1.1");
  client.println("Host: " + String(serverHost) + ":" + String(serverPort));
  client.println("Content-Type: application/json");
  client.println("Content-Length: " + String(payload.length()));
  client.println("Connection: close");
  client.println();
  client.print(payload);

  unsigned long timeout = millis();
  while (client.connected() && millis() - timeout < 3000UL) {
    while (client.available()) client.read();
  }
  client.stop();
}

bool registerIpToServer() {
  if (WiFi.status() != WL_CONNECTED) return false;

  WiFiClient client;
  if (!client.connect(serverHost, serverPort)) {
    Serial.println("Chua ket noi duoc FastAPI de dang ky IP.");
    return false;
  }
  String payload = "{\"ip\":\"" + WiFi.localIP().toString() + "\"}";
  client.println("POST /api/device/register HTTP/1.1");
  client.println("Host: " + String(serverHost) + ":" + String(serverPort));
  client.println("Content-Type: application/json");
  client.println("Content-Length: " + String(payload.length()));
  client.println("Connection: close");
  client.println();
  client.print(payload);

  String resp = "";
  unsigned long timeout = millis();
  while (client.connected() && millis() - timeout < 3000UL) {
    while (client.available()) {
      resp += (char)client.read();
      timeout = millis();
    }
  }
  client.stop();

  if (resp.indexOf("200 OK") == -1) {
    return false;
  }

  int idx = resp.indexOf("\"server_epoch\":");
  if (idx != -1) {
    long epoch = resp.substring(idx + 15).toInt();
    syncTimeFromEpoch(epoch);
  }
  Serial.println("Da dang ky IP len Server: " + WiFi.localIP().toString());
  return true;
}

void sendWateringDoneToServer(const String& modeStr, const String& reason, int cyclesDone, int finishedZone) {
  bool s1Dry = isSoil1Dry();
  int  s1Pct = s1Dry ? 35 : 80;
  bool s2Dry = isSoil2Dry();
  int  s2Pct = s2Dry ? 35 : 80;

  String payload = "{";
  payload += "\"mode\":\"" + modeStr + "\",";
  payload += "\"reason\":\"" + reason + "\",";
  payload += "\"stage\":\"" + currentStage + "\",";
  payload += "\"target_moisture\":" + String(targetMoisturePct) + ",";
  payload += "\"soil1_dry\":" + String(s1Dry ? "true" : "false") + ",";
  payload += "\"soil1_percent\":" + String(s1Pct) + ",";
  payload += "\"soil2_dry\":" + String(s2Dry ? "true" : "false") + ",";
  payload += "\"soil2_percent\":" + String(s2Pct) + ",";
  payload += "\"active_zone\":0,";
  payload += "\"finished_zone\":" + String(finishedZone) + ",";
  payload += "\"valve_on\":false,";
  payload += "\"pump_on\":false,";
  payload += "\"cycles_done\":" + String(cyclesDone) + ",";
  payload += "\"auto_locked\":" + String(autoWateringLocked ? "true" : "false");
  payload += "}";
  postJsonToServer("/api/device/watering-done", payload);
  Serial.printf("[CHOT PHIEN TUOI] mode=%s | reason=%s | khu1=%d%% | khu2=%d%%\n",
                modeStr.c_str(), reason.c_str(), s1Pct, s2Pct);
}

void finishWateringSession(const String& reason) {
  stopAllActuators();
  String modeStr   = (wateringMode == MODE_MANUAL) ? "MANUAL" : "AUTO";
  int doneCycles   = currentCycle;
  int finishedZone = activeZone;

  if (wateringMode == MODE_AUTO) {
    autoWateringLocked = true;
    Serial.println("[LOCK] Da khoa tuoi tu dong den chu ky gui anh tiep theo.");
  }

  wateringMode           = MODE_NONE;
  wateringState          = STATE_IDLE;
  activeZone             = 0;
  pendingZone2           = false;
  anyZoneFailedMaxCycles = false;
  currentCycle           = 0;
  singleShotManual       = false;

  sendWateringDoneToServer(modeStr, reason, doneCycles, finishedZone);
}

// Bắt đầu phiên tưới tự động: Chỉ kích hoạt khi ít nhất 1 khu vực thực sự ĐẤT KHÔ
int startAutoWateringSession() {
  if (autoWateringLocked || wateringState != STATE_IDLE) {
    return 0;
  }

  bool s1Dry = isSoil1Dry();
  bool s2Dry = isSoil2Dry();
  int  s1Pct = s1Dry ? 35 : 80;
  int  s2Pct = s2Dry ? 35 : 80;

  bool need1 = s1Dry && (s1Pct < targetMoisturePct);
  bool need2 = s2Dry && (s2Pct < targetMoisturePct);

  Serial.printf("[CHECK AUTO] IO13(Khu1)=%s (%d%%) | IO15(Khu2)=%s (%d%%) | Nguong=%d%%\n",
                s1Dry ? "KHO" : "AM", s1Pct, s2Dry ? "KHO" : "AM", s2Pct, targetMoisturePct);

  if (!need1 && !need2) {
    Serial.println("[AUTO] Ca 2 khu deu du am -> KHONG tuoi.");
    return 0;
  }

  if (need1) {
    activeZone   = 1;
    pendingZone2 = need2;
  } else {
    activeZone   = 2;
    pendingZone2 = false;
  }

  anyZoneFailedMaxCycles = false;
  wateringMode           = MODE_AUTO;
  wateringState          = STATE_PUMPING;
  pumpDurationMs         = AUTO_PUMP_TIME_MS;
  maxCycles              = MAX_WATERING_CYCLES;
  currentCycle           = 1;
  singleShotManual       = false;
  stateStartTime         = millis();

  activateZoneIrrigation(activeZone);
  Serial.printf("[AUTO] Bat dau tuoi Khu %d (%s) nhip 1/%d | pendingZone2=%d\n",
                activeZone, (activeZone == 1 ? "NO" : "NC"), maxCycles, pendingZone2 ? 1 : 0);
  return activeZone;
}

// ================= 8. CÁC ENDPOINT HTTP TRÊN ESP32-CAM =================
void handleSensors() {
  bool s1Dry = isSoil1Dry();
  int  s1Pct = s1Dry ? 35 : 80;
  bool s2Dry = isSoil2Dry();
  int  s2Pct = s2Dry ? 35 : 80;

  Serial.printf("[SENSORS] IO13(Khu1)=%s (%d%%) | IO15(Khu2)=%s (%d%%)\n",
                s1Dry ? "KHO" : "AM", s1Pct, s2Dry ? "KHO" : "AM", s2Pct);

  String json = "{";
  json += "\"soil1_dry\":" + String(s1Dry ? "true" : "false") + ",";
  json += "\"soil1_percent\":" + String(s1Pct) + ",";
  json += "\"soil2_dry\":" + String(s2Dry ? "true" : "false") + ",";
  json += "\"soil2_percent\":" + String(s2Pct) + ",";
  json += "\"active_zone\":" + String(activeZone) + ",";
  json += "\"valve_on\":" + String(isValveOn ? "true" : "false") + ",";
  json += "\"pump_on\":" + String(isPumpOn ? "true" : "false") + ",";
  json += "\"stage\":\"" + currentStage + "\",";
  json += "\"target_moisture\":" + String(targetMoisturePct) + ",";
  json += "\"auto_locked\":" + String(autoWateringLocked ? "true" : "false");
  json += "}";

  server.send(200, "application/json", json);
}

void handleCapture() {
  camera_fb_t* fb = esp_camera_fb_get();
  if (fb) esp_camera_fb_return(fb);
  fb = esp_camera_fb_get();

  if (!fb) {
    server.send(500, "application/json", "{\"error\":\"Camera capture failed\"}");
    return;
  }

  WiFiClient client = server.client();
  client.println("HTTP/1.1 200 OK");
  client.println("Content-Type: image/jpeg");
  client.println("Content-Length: " + String(fb->len));
  client.println("Connection: close");
  client.println();

  const size_t chunkSize = 1024;
  for (size_t offset = 0; offset < fb->len; offset += chunkSize) {
    size_t len = (fb->len - offset < chunkSize) ? (fb->len - offset) : chunkSize;
    client.write(fb->buf + offset, len);
  }
  esp_camera_fb_return(fb);
}

void handleSetStage() {
  if (!server.hasArg("stage")) {
    server.send(400, "application/json", "{\"error\":\"Thieu tham so stage\"}");
    return;
  }
  updateStageLocal(server.arg("stage"));
  String json = "{\"stage\":\"" + currentStage + "\",\"target_moisture\":" + String(targetMoisturePct) + "}";
  server.send(200, "application/json", json);
}

void handlePumpOn() {
  int reqZone = server.hasArg("zone") ? server.arg("zone").toInt() : 0;
  bool s1Dry  = isSoil1Dry();
  int  s1Pct  = s1Dry ? 35 : 80;
  bool s2Dry  = isSoil2Dry();
  int  s2Pct  = s2Dry ? 35 : 80;

  if (reqZone == 1) {
    activeZone   = 1;
    pendingZone2 = false;
  } else if (reqZone == 2) {
    activeZone   = 2;
    pendingZone2 = false;
  } else {
    bool need1 = s1Dry && (s1Pct < targetMoisturePct);
    bool need2 = s2Dry && (s2Pct < targetMoisturePct);
    if (need1) {
      activeZone   = 1;
      pendingZone2 = need2;
    } else if (need2) {
      activeZone   = 2;
      pendingZone2 = false;
    } else {
      activeZone   = 1;
      pendingZone2 = false;
    }
  }

  int zoneSoilPct = (activeZone == 2) ? s2Pct : s1Pct;
  if (zoneSoilPct >= targetMoisturePct - 5 && !pendingZone2) {
    singleShotManual = true;
    maxCycles        = 1;
  } else {
    singleShotManual = false;
    maxCycles        = MAX_WATERING_CYCLES;
  }

  anyZoneFailedMaxCycles = false;
  wateringMode           = MODE_MANUAL;
  wateringState          = STATE_PUMPING;
  pumpDurationMs         = MANUAL_PUMP_TIME_MS;
  currentCycle           = 1;
  stateStartTime         = millis();

  activateZoneIrrigation(activeZone);

  String json = "{";
  json += "\"pump_on\":true,";
  json += "\"valve_on\":" + String(isValveOn ? "true" : "false") + ",";
  json += "\"active_zone\":" + String(activeZone) + ",";
  json += "\"mode\":\"MANUAL\",";
  json += "\"stage\":\"" + currentStage + "\",";
  json += "\"target_moisture\":" + String(targetMoisturePct) + ",";
  json += "\"soil1_percent\":" + String(s1Pct) + ",";
  json += "\"soil2_percent\":" + String(s2Pct) + ",";
  json += "\"message\":\"Da bat bom thu cong 10s cho Khu " + String(activeZone) + "\"";
  json += "}";
  server.send(200, "application/json", json);
}

void handlePumpOff() {
  int doneCycles   = currentCycle;
  int finishedZone = activeZone;
  bool wasAuto     = (wateringMode == MODE_AUTO);

  stopAllActuators();
  if (wasAuto) autoWateringLocked = true;

  wateringMode           = MODE_NONE;
  wateringState          = STATE_IDLE;
  activeZone             = 0;
  pendingZone2           = false;
  anyZoneFailedMaxCycles = false;
  currentCycle           = 0;
  singleShotManual       = false;

  bool s1Dry = isSoil1Dry();
  int  s1Pct = s1Dry ? 35 : 80;
  bool s2Dry = isSoil2Dry();
  int  s2Pct = s2Dry ? 35 : 80;

  String json = "{";
  json += "\"pump_on\":false,";
  json += "\"valve_on\":false,";
  json += "\"active_zone\":0,";
  json += "\"finished_zone\":" + String(finishedZone) + ",";
  json += "\"reason\":\"MANUAL_USER_STOP\",";
  json += "\"stage\":\"" + currentStage + "\",";
  json += "\"target_moisture\":" + String(targetMoisturePct) + ",";
  json += "\"soil1_dry\":" + String(s1Dry ? "true" : "false") + ",";
  json += "\"soil1_percent\":" + String(s1Pct) + ",";
  json += "\"soil2_dry\":" + String(s2Dry ? "true" : "false") + ",";
  json += "\"soil2_percent\":" + String(s2Pct) + ",";
  json += "\"cycles_done\":" + String(doneCycles) + ",";
  json += "\"auto_locked\":" + String(autoWateringLocked ? "true" : "false") + ",";
  json += "\"message\":\"Da tat bom va dua van ve vi tri nghi\"";
  json += "}";
  server.send(200, "application/json", json);
}

void handlePumpAuto() {
  autoWateringLocked = false;
  int startedZone = startAutoWateringSession();
  String json = "{";
  json += "\"pump_on\":" + String(startedZone > 0 ? "true" : "false") + ",";
  json += "\"valve_on\":" + String(isValveOn ? "true" : "false") + ",";
  json += "\"active_zone\":" + String(startedZone);
  json += "}";
  server.send(200, "application/json", json);
}

// ================= 9. CHU KỲ GỬI ẢNH ĐỊNH KỲ 2 GIỜ & ĐỒNG BỘ OFFLINE =================
String extractStageFromResponse(const String& resp) {
  if (resp.indexOf("\"flowering\"") != -1) return "flowering";
  if (resp.indexOf("\"fruiting\"")  != -1) return "fruiting";
  if (resp.indexOf("\"seedling\"")  != -1) return "seedling";
  return "seedling";
}

bool uploadReportToServer(bool s1Dry, int s1Pct, bool s2Dry, int s2Pct,
                          bool pumpOn, int zone, const uint8_t* imgBuf, size_t imgLen,
                          const String& recordedAt, bool isOfflineSync, String& outResp) {
  WiFiClient client;
  if (!client.connect(serverHost, serverPort)) return false;

  String boundary = "----ESP32CamBoundary";
  String head = "";
  head += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"soil1_dry\"\r\n\r\n" + String(s1Dry ? 1 : 0) + "\r\n";
  head += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"soil1_percent\"\r\n\r\n" + String(s1Pct) + "\r\n";
  head += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"soil2_dry\"\r\n\r\n" + String(s2Dry ? 1 : 0) + "\r\n";
  head += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"soil2_percent\"\r\n\r\n" + String(s2Pct) + "\r\n";
  head += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"pump_on\"\r\n\r\n" + String(pumpOn ? 1 : 0) + "\r\n";
  head += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"active_zone\"\r\n\r\n" + String(zone) + "\r\n";
  head += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"is_offline_sync\"\r\n\r\n" + String(isOfflineSync ? 1 : 0) + "\r\n";
  if (recordedAt.length() > 0) {
    head += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"recorded_at\"\r\n\r\n" + recordedAt + "\r\n";
  }
  head += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"image\"; filename=\"tomato.jpg\"\r\nContent-Type: image/jpeg\r\n\r\n";
  String tail = "\r\n--" + boundary + "--\r\n";

  size_t totalLen = head.length() + imgLen + tail.length();
  client.println("POST /api/analyze HTTP/1.1");
  client.println("Host: " + String(serverHost) + ":" + String(serverPort));
  client.println("Content-Type: multipart/form-data; boundary=" + boundary);
  client.println("Content-Length: " + String(totalLen));
  client.println("Connection: close");
  client.println();

  client.print(head);
  const size_t chunkSize = 1024;
  for (size_t offset = 0; offset < imgLen; offset += chunkSize) {
    size_t len = (imgLen - offset < chunkSize) ? (imgLen - offset) : chunkSize;
    client.write(imgBuf + offset, len);
  }
  client.print(tail);

  outResp = "";
  unsigned long timeout = millis();
  while (client.connected() && millis() - timeout < 10000UL) {
    while (client.available()) {
      outResp += (char)client.read();
      timeout = millis();
    }
  }
  client.stop();
  return outResp.indexOf("200 OK") != -1;
}

void flushOfflineQueue() {
  while (offlineCount > 0) {
    OfflineRecord& rec = offlineQueue[0];
    String dummyResp;
    bool ok = uploadReportToServer(rec.soil1Dry, rec.soil1Pct, rec.soil2Dry, rec.soil2Pct,
                                   rec.pumpOn, rec.activeZone, rec.imgBuf, rec.imgLen,
                                   String(rec.timestamp), true, dummyResp);
    if (!ok) {
      Serial.println("[OFFLINE] Gui bu that bai, giu lai hang doi cho chu ky sau.");
      return;
    }
    Serial.printf("[OFFLINE] Da dong bo thanh cong ban ghi luc %s\n", rec.timestamp);
    if (rec.imgBuf) free(rec.imgBuf);
    for (int i = 1; i < offlineCount; i++) {
      offlineQueue[i - 1] = offlineQueue[i];
    }
    offlineCount--;
  }
}

void sendAutoReportToServer() {
  autoWateringLocked = false;

  bool s1Dry = isSoil1Dry();
  int  s1Pct = s1Dry ? 35 : 80;
  bool s2Dry = isSoil2Dry();
  int  s2Pct = s2Dry ? 35 : 80;

  camera_fb_t* fb = esp_camera_fb_get();
  if (fb) esp_camera_fb_return(fb);
  fb = esp_camera_fb_get();
  if (!fb) return;

  bool sentOk = false;
  String response = "";

  if (WiFi.status() == WL_CONNECTED) {
    isRegistered = registerIpToServer();
    if (isRegistered) {
      flushOfflineQueue();
      sentOk = uploadReportToServer(s1Dry, s1Pct, s2Dry, s2Pct,
                                    isPumpOn, activeZone, fb->buf, fb->len,
                                    getFormattedLocalTime(), false, response);
    }
  }

  if (sentOk) {
    esp_camera_fb_return(fb);
    updateStageLocal(extractStageFromResponse(response));
    if (response.indexOf("\"WATER_NOW\"") != -1) {
      startAutoWateringSession();
    }
  } else {
    Serial.printf("[OFFLINE] Mat ket noi Server -> Luu hang doi & dung giai doan cu (%s, nguong %d%%)\n",
                  currentStage.c_str(), targetMoisturePct);
    pushOfflineRecord(s1Dry, s1Pct, s2Dry, s2Pct, isPumpOn, activeZone, fb->buf, fb->len);
    esp_camera_fb_return(fb);

    if ((s1Dry && s1Pct < targetMoisturePct) || (s2Dry && s2Pct < targetMoisturePct)) {
      startAutoWateringSession();
    }
  }
}

void setup() {
  setPumpPhysical(false);
  setValveZone2(false);

  Serial.begin(115200);
  delay(500);

  pinMode(SOIL1_DO_PIN, INPUT);
  pinMode(SOIL2_DO_PIN, INPUT);

  if (!initCamera()) return;

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid, password);
  Serial.print("Dang ket noi Hotspot");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nWiFi OK! IP ESP32-CAM: " + WiFi.localIP().toString());

  server.on("/sensors",   HTTP_GET,  handleSensors);
  server.on("/capture",   HTTP_GET,  handleCapture);
  server.on("/stage",     HTTP_POST, handleSetStage);
  server.on("/pump/on",   HTTP_POST, handlePumpOn);
  server.on("/pump/off",  HTTP_POST, handlePumpOff);
  server.on("/pump/auto", HTTP_POST, handlePumpAuto);
  server.begin();

  isRegistered = registerIpToServer();
}

void loop() {
  unsigned long now = millis();

  if (WiFi.status() != WL_CONNECTED) {
    isRegistered = false;
    wifiWasDisconnected = true;
    if (now - lastWifiRetry >= WIFI_RETRY_MS) {
      lastWifiRetry = now;
      WiFi.reconnect();
    }
  } else {
    if (wifiWasDisconnected) {
      wifiWasDisconnected = false;
      isRegistered = registerIpToServer();
    }
    server.handleClient();
  }

  now = millis();

  // ================= XỬ LÝ MÁY TRẠNG THÁI BƠM & ĐIỀU TIẾT VAN 2 KHU =================
  if (wateringState == STATE_PUMPING) {
    if (now - stateStartTime >= pumpDurationMs) {
      setPumpPhysical(false);

      if (wateringMode == MODE_MANUAL && singleShotManual && !pendingZone2) {
        finishWateringSession("MANUAL_TARGET_REACHED");
      } else {
        wateringState  = STATE_SOAKING;
        stateStartTime = millis();
        Serial.printf("[SOAK] Khu %d nghi 5s sau nhip %d/%d de do cam bien dat...\n",
                      activeZone, currentCycle, maxCycles);
      }
    }
  } else if (wateringState == STATE_SOAKING) {
    if (now - stateStartTime >= SOAK_TIME_MS) {
      bool zoneDry    = (activeZone == 2) ? isSoil2Dry() : isSoil1Dry();
      int zoneSoilPct = zoneDry ? 35 : 80;
      bool targetReached = (!zoneDry) || ((wateringMode == MODE_MANUAL)
                             ? (zoneSoilPct >= targetMoisturePct - 5)
                             : (zoneSoilPct >= targetMoisturePct));

      if (targetReached || currentCycle >= maxCycles) {
        if (!targetReached) {
          anyZoneFailedMaxCycles = true; // Chỉ đánh dấu khi khu VỪA TƯỚI chạy đủ 3 nhịp vẫn khô
        }
        Serial.printf("[DONE ZONE %d] Dat am=%d | Nhip=%d/%d | Soil=%d%%\n",
                      activeZone, targetReached ? 1 : 0, currentCycle, maxCycles, zoneSoilPct);

        if (activeZone == 1 && pendingZone2) {
          pendingZone2 = false;
          bool s2Dry = isSoil2Dry();
          int  s2Pct = s2Dry ? 35 : 80;
          if (s2Dry && s2Pct < targetMoisturePct) {
            activeZone     = 2;
            currentCycle   = 1;
            maxCycles      = MAX_WATERING_CYCLES;
            wateringState  = STATE_PUMPING;
            stateStartTime = millis();
            activateZoneIrrigation(2);
            Serial.printf("[SWITCH -> ZONE 2] Chuyen van sang NC & bat dau nhip 1/%d (Soil2=%d%%)\n",
                          maxCycles, s2Pct);
            return;
          }
        }

        String reason;
        if (wateringMode == MODE_MANUAL) {
          reason = anyZoneFailedMaxCycles ? "MANUAL_MAX_CYCLES_STILL_DRY" : "MANUAL_TARGET_REACHED";
        } else {
          reason = anyZoneFailedMaxCycles ? "AUTO_MAX_CYCLES_STILL_DRY" : "AUTO_TARGET_REACHED";
        }
        finishWateringSession(reason);
      } else {
        currentCycle++;
        wateringState  = STATE_PUMPING;
        stateStartTime = millis();
        activateZoneIrrigation(activeZone);
        Serial.printf("[NEXT] Khu %d chua du am (%d%% < %d%%) -> Bat nhip %d/%d\n",
                      activeZone, zoneSoilPct, targetMoisturePct, currentCycle, maxCycles);
      }
    }
  }

  // ================= CHU KỲ GỬI ẢNH ĐỊNH KỲ 2 GIỜ =================
  now = millis();
  if (wateringState == STATE_IDLE && (lastAutoTime == 0 || (now - lastAutoTime >= AUTO_INTERVAL_MS))) {
    lastAutoTime = now;
    sendAutoReportToServer();
  }
}

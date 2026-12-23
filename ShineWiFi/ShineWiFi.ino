#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPUpdateServer.h>
#include <ModbusMaster.h>

// --- 1. CẤU HÌNH MẠNG & THIẾT BỊ ---
const char* ssid = "TUAN BIEN";
const char* password = "76767676"; // <--- ĐIỀN MẬT KHẨU WIFI CỦA BẠN VÀO ĐÂY
const char* DATALOGGER_SN = "XGD4A454YG";    // SN trên vỏ ShineWiFi-X
const float MAX_INVERTER_W = 5000.0;         // Công suất tối đa Growatt MIN 5000TL-X

// Cấu hình IP tĩnh (giữ nguyên IP 192.168.1.15)
IPAddress local_IP(192, 168, 1, 15);
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);
IPAddress primaryDNS(8, 8, 8, 8);

ESP8266WebServer server(80);
ESP8266HTTPUpdateServer httpUpdater;
ModbusMaster node;

// --- 2. BIẾN LƯU TRỮ DỮ LIỆU ---
struct GrowattData {
  int status = 0;
  float pvPower = 0;
  float pv1Volt = 0, pv1Curr = 0, pv1Power = 0;
  float pv2Volt = 0, pv2Curr = 0, pv2Power = 0;
  float acPower = 0;
  float acVolt = 0, acCurr = 0, acFreq = 0;
  float todayEnergy = 0;
  float totalEnergy = 0;
  float temp = 0;
  int limitPercent = 100;
  int limitWatt = 5000;
  uint32_t txCount = 0;
  uint32_t okCount = 0;
  bool online = false;
} invData;

unsigned long lastPollTime = 0;
unsigned long lastCloudTime = 0;

// --- 3. ĐỌC DỮ LIỆU MODBUS CHUẨN CHO GROWATT MIN 5000TL-X (V1.24) ---
void readGrowattMIN() {
  invData.txCount++;
  // Đọc khối 1: Input Registers từ 3000 đến 3049
  uint8_t result = node.readInputRegisters(3000, 50);
  
  if (result == node.ku8MBSuccess) {
    invData.okCount++;
    invData.online = true;

    invData.status = node.getResponseBuffer(0); // 3000: Trạng thái (1 = Normal)

    // 3001-3002: Tổng công suất PV (32-bit, đơn vị 0.1W)
    uint32_t ppv = ((uint32_t)node.getResponseBuffer(1) << 16) | node.getResponseBuffer(2);
    invData.pvPower = ppv * 0.1;

    // 3003-3006: PV1 (V, A, W)
    invData.pv1Volt = node.getResponseBuffer(3) * 0.1;
    invData.pv1Curr = node.getResponseBuffer(4) * 0.1;
    uint32_t ppv1 = ((uint32_t)node.getResponseBuffer(5) << 16) | node.getResponseBuffer(6);
    invData.pv1Power = ppv1 * 0.1;

    // 3007-3010: PV2 (V, A, W)
    invData.pv2Volt = node.getResponseBuffer(7) * 0.1;
    invData.pv2Curr = node.getResponseBuffer(8) * 0.1;
    uint32_t ppv2 = ((uint32_t)node.getResponseBuffer(9) << 16) | node.getResponseBuffer(10);
    invData.pv2Power = ppv2 * 0.1;

    // 3023-3024: Công suất AC phát ra (32-bit, đơn vị 0.1W)
    uint32_t pac = ((uint32_t)node.getResponseBuffer(23) << 16) | node.getResponseBuffer(24);
    invData.acPower = pac * 0.1;

    // 3025: Tần số lưới (đơn vị 0.01Hz -> chia 100 ra 50.00Hz)
    invData.acFreq = node.getResponseBuffer(25) * 0.01;

    // 3026-3027: Điện áp & Dòng điện AC pha 1
    invData.acVolt = node.getResponseBuffer(26) * 0.1;
    invData.acCurr = node.getResponseBuffer(27) * 0.1;
  } else {
    invData.online = false;
  }

  delay(80); // Nghỉ tránh nghẽn bus UART

  // Đọc khối 2: Input Registers từ 3050 đến 3095 (Sản lượng & Nhiệt độ)
  uint8_t result2 = node.readInputRegisters(3050, 46);
  if (result2 == node.ku8MBSuccess) {
    // 3051-3052: Sản lượng hôm nay (0.1 kWh)
    uint32_t eToday = ((uint32_t)node.getResponseBuffer(1) << 16) | node.getResponseBuffer(2);
    invData.todayEnergy = eToday * 0.1;

    // 3053-3054: Tổng sản lượng (0.1 kWh)
    uint32_t eTotal = ((uint32_t)node.getResponseBuffer(3) << 16) | node.getResponseBuffer(4);
    invData.totalEnergy = eTotal * 0.1;

    // 3093: Nhiệt độ biến tần (0.1 °C)
    invData.temp = node.getResponseBuffer(43) * 0.1;
  }

  delay(80);

  // Đọc Holding Register số 3 để lấy % giới hạn công suất hiện tại
  uint8_t result3 = node.readHoldingRegisters(3, 1);
  if (result3 == node.ku8MBSuccess) {
    invData.limitPercent = node.getResponseBuffer(0);
    invData.limitWatt = (int)((invData.limitPercent / 100.0) * MAX_INVERTER_W);
  }
}

// --- 4. GHI GIỚI HẠN CÔNG SUẤT (WATT -> %) XUỐNG GROWATT ---
bool setPowerLimitWatt(int targetWatt) {
  if (targetWatt < 0) targetWatt = 0;
  if (targetWatt > MAX_INVERTER_W) targetWatt = (int)MAX_INVERTER_W;

  // Quy đổi Watt sang % (0 - 100%)
  int pct = round((targetWatt / MAX_INVERTER_W) * 100.0);
  
  uint8_t res = node.writeSingleRegister(3, pct);
  if (res == node.ku8MBSuccess) {
    invData.limitPercent = pct;
    invData.limitWatt = targetWatt;
    return true;
  }
  return false;
}

// --- 5. GIỮ KẾT NỐI CLOUD GROWATT (SHINEPHONE) ---
void sendToGrowattCloud() {
  if (WiFi.status() != WL_CONNECTED || !invData.online) return;
  WiFiClient client;
  if (client.connect("growatt.com", 5279)) {
    String pingPacket = String("SN:") + DATALOGGER_SN + ";PV:" + String(invData.pvPower, 1) + ";AC:" + String(invData.acPower, 1);
    client.print(pingPacket);
    client.stop();
  }
}

// --- 6. GIAO DIỆN WEB & API JSON ---
void handleRoot() {
  String html = R"rawliteral(
<!DOCTYPE html>
<html lang="vi">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0">
  <title>Growatt MIN 5000TL-X</title>
  <style>
    body { font-family: Arial, sans-serif; background: #0f172a; color: #f8fafc; margin: 0; padding: 15px; }
    .card { background: #1e293b; border-radius: 12px; padding: 16px; margin-bottom: 14px; box-shadow: 0 4px 6px rgba(0,0,0,0.3); }
    .header { display: flex; justify-content: space-between; align-items: center; }
    .badge { padding: 4px 10px; border-radius: 20px; font-weight: bold; font-size: 13px; background: #065f46; color: #34d399; }
    .offline { background: #7f1d1d; color: #f87171; }
    .grid { display: grid; grid-template-columns: 1fr 1fr; gap: 12px; }
    .val { font-size: 26px; font-weight: bold; color: #fbbf24; margin: 6px 0; }
    .val-green { color: #34d399; }
    .sub { font-size: 12px; color: #94a3b8; }
    input[type="number"] { width: 100%; padding: 12px; font-size: 18px; border-radius: 8px; border: 1px solid #475569; background: #0f172a; color: #fff; box-sizing: border-box; margin: 10px 0; }
    button { width: 100%; padding: 12px; font-size: 16px; font-weight: bold; border: none; border-radius: 8px; background: #2563eb; color: white; cursor: pointer; }
    button:active { background: #1d4ed8; }
    .footer { display: flex; justify-content: space-between; font-size: 12px; color: #94a3b8; margin-top: 10px; }
    a { color: #38bdf8; text-decoration: none; }
  </style>
</head>
<body>
  <div class="card header">
    <div>
      <div style="font-weight:bold; font-size:18px;">Growatt MIN 5000TL-X</div>
      <div class="sub">SN: XGD4A454YG • IP: 192.168.1.15</div>
    </div>
    <div id="statusBadge" class="badge">ONLINE</div>
  </div>

  <div class="grid">
    <div class="card">
      <div class="sub">Công suất PV</div>
      <div class="val" id="pvPower">0 W</div>
      <div class="sub" id="pvDetail">PV1: 0V/0A • PV2: 0V/0A</div>
    </div>
    <div class="card">
      <div class="sub">Công suất AC phát</div>
      <div class="val val-green" id="acPower">0 W</div>
      <div class="sub" id="acDetail">230V • 50.0Hz • 0°C</div>
    </div>
    <div class="card">
      <div class="sub">Hôm nay</div>
      <div class="val" style="color:#38bdf8;" id="todayEnergy">0.0 kWh</div>
    </div>
    <div class="card">
      <div class="sub">Tổng sản lượng</div>
      <div class="val" style="color:#a78bfa;" id="totalEnergy">0.0 kWh</div>
    </div>
  </div>

  <div class="card">
    <div style="font-weight:bold; margin-bottom:4px;">Giới hạn công suất phát (0 - 5000 W)</div>
    <div class="sub">Đang đặt: <b id="curLimit" style="color:#fbbf24;">5000 W (100%)</b></div>
    <input type="number" id="wattInput" min="0" max="5000" step="50" placeholder="Nhập số Watt (VD: 2500)">
    <button onclick="sendLimit()">Gửi mức công suất xuống Growatt</button>
    <div id="msg" class="sub" style="margin-top:8px; color:#34d399;"></div>
  </div>

  <div class="footer">
    <span id="txInfo">TX: 0 | OK: 0</span>
    <a href="/update">Cập nhật Firmware (OTA)</a>
  </div>

  <script>
    function fetchData() {
      fetch('/api/data').then(r => r.json()).then(d => {
        document.getElementById('pvPower').innerText = Math.round(d.pvPower) + ' W';
        document.getElementById('pvDetail').innerText = `PV1:${d.pv1Volt}V/${d.pv1Curr}A • PV2:${d.pv2Volt}V/${d.pv2Curr}A`;
        document.getElementById('acPower').innerText = Math.round(d.acPower) + ' W';
        document.getElementById('acDetail').innerText = `${d.acVolt}V • ${d.acFreq}Hz • ${d.temp}°C`;
        document.getElementById('todayEnergy').innerText = d.todayEnergy.toFixed(1) + ' kWh';
        document.getElementById('totalEnergy').innerText = d.totalEnergy.toFixed(1) + ' kWh';
        document.getElementById('curLimit').innerText = `${d.limitWatt} W (${d.limitPercent}%)`;
        document.getElementById('txInfo').innerText = `TX: ${d.txCount} | OK: ${d.okCount}`;
        
        const b = document.getElementById('statusBadge');
        if(d.online) { b.innerText = 'ONLINE'; b.className = 'badge'; }
        else { b.innerText = 'OFFLINE'; b.className = 'badge offline'; }
      });
    }

    function sendLimit() {
      const w = document.getElementById('wattInput').value;
      if(w === '') return;
      document.getElementById('msg').innerText = 'Đang gửi lệnh...';
      fetch('/api/limit?w=' + w).then(r => r.json()).then(d => {
        document.getElementById('msg').innerText = d.ok ? 'Đã cập nhật thành công!' : 'Lỗi ghi thanh ghi!';
        fetchData();
      });
    }

    setInterval(fetchData, 2000);
    fetchData();
  </script>
</body>
</html>
)rawliteral";
  server.send(200, "text/html", html);
}

// API trả về JSON cho Web và cho ESP32 Senergy 4k đọc
void handleApiData() {
  String json = "{";
  json += "\"online\":" + String(invData.online ? "true" : "false") + ",";
  json += "\"pvPower\":" + String(invData.pvPower, 1) + ",";
  json += "\"pv1Volt\":" + String(invData.pv1Volt, 1) + ",";
  json += "\"pv1Curr\":" + String(invData.pv1Curr, 1) + ",";
  json += "\"pv2Volt\":" + String(invData.pv2Volt, 1) + ",";
  json += "\"pv2Curr\":" + String(invData.pv2Curr, 1) + ",";
  json += "\"acPower\":" + String(invData.acPower, 1) + ",";
  json += "\"acVolt\":" + String(invData.acVolt, 1) + ",";
  json += "\"acFreq\":" + String(invData.acFreq, 2) + ",";
  json += "\"todayEnergy\":" + String(invData.todayEnergy, 2) + ",";
  json += "\"totalEnergy\":" + String(invData.totalEnergy, 1) + ",";
  json += "\"temp\":" + String(invData.temp, 1) + ",";
  json += "\"limitPercent\":" + String(invData.limitPercent) + ",";
  json += "\"limitWatt\":" + String(invData.limitWatt) + ",";
  json += "\"txCount\":" + String(invData.txCount) + ",";
  json += "\"okCount\":" + String(invData.okCount);
  json += "}";
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", json);
}

// API nhận lệnh giới hạn công suất từ Web hoặc từ ESP32 Senergy 4k
void handleApiLimit() {
  if (server.hasArg("w")) {
    int w = server.arg("w").toInt();
    bool ok = setPowerLimitWatt(w);
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.send(200, "application/json", String("{\"ok\":") + (ok ? "true" : "false") + ",\"limitWatt\":" + String(invData.limitWatt) + "}");
  } else {
    server.send(400, "application/json", "{\"ok\":false}");
  }
}

void setup() {
  Serial.begin(9600);
  node.begin(1, Serial);

  WiFi.mode(WIFI_STA);
  WiFi.config(local_IP, gateway, subnet, primaryDNS);
  WiFi.begin(ssid, password);

  int retry = 0;
  while (WiFi.status() != WL_CONNECTED && retry < 30) {
    delay(500);
    retry++;
  }

  // Khởi tạo OTA tại đường dẫn http://192.168.1
  httpUpdater.setup(&server);

  server.on("/", handleRoot);
  server.on("/api/data", handleApiData);
  server.on("/api/limit", handleApiLimit);
  server.begin();
}

void loop() {
  server.handleClient();

  if (millis() - lastPollTime > 2000) {
    lastPollTime = millis();
    readGrowattMIN();
  }

  if (millis() - lastCloudTime > 60000) {
    lastCloudTime = millis();
    sendToGrowattCloud();
  }
}

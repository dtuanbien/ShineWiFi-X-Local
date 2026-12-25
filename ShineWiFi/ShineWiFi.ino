#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <EEPROM.h>
#include <SoftwareSerial.h>
#include <ModbusMaster.h>

// --- CAU HINH WI-FI CHINH & WI-FI PHU ---
const char* WIFI_SSID = "TUAN BIEN";
const char* WIFI_PASS = "76767676";

const char* AP_SSID   = "Growatt-Shine";
const char* AP_PASS   = "12345678";

IPAddress local_IP(192, 168, 1, 15);
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);

// --- CAU HINH CHAN RS485 (TX1 = GPIO2, IO0 = GPIO0) ---
SoftwareSerial rs485Serial(2, 0);
ModbusMaster node;

ESP8266WebServer server(80);

// --- BIEN LUU THONG SO GROWATT ---
uint16_t invStatus = 0;
float pvTotalW = 0, pv1V = 0, pv1I = 0, pv1W = 0;
float pv2V = 0, pv2I = 0, pv2W = 0;
float acPowerW = 0, gridHz = 0, gridV = 0, gridI = 0;
float todayKwh = 0, totalKwh = 0, invTemp = 0;

// --- BIEN CAI DAT LUU EEPROM ---
bool fullGridMode = true;     // true = Bat hoa luoi het CS PV, false = Chay bam tai / gioi han CS
bool useMeterMode = true;     // true = Dung Meter ngoai (Reg 122/123), false = Dung Reg 3
uint16_t powerLimitPct = 10;  // % cong suat (0 - 100%)

bool invWasOnline = false;    // Theo doi khoanh khac bien tan thuc day buoi sang
unsigned long lastRead = 0;

void saveConfigEEPROM() {
  EEPROM.write(0, 0xA5); // Dau hieu da co du lieu hop le
  EEPROM.write(1, fullGridMode ? 1 : 0);
  EEPROM.write(2, useMeterMode ? 1 : 0);
  EEPROM.write(3, (uint8_t)constrain(powerLimitPct, 0, 100));
  EEPROM.commit();
}

void loadConfigEEPROM() {
  EEPROM.begin(32);
  if (EEPROM.read(0) == 0xA5) {
    fullGridMode  = (EEPROM.read(1) == 1);
    useMeterMode  = (EEPROM.read(2) == 1);
    powerLimitPct = constrain(EEPROM.read(3), 0, 100);
  } else {
    // Lan dau chay chua co EEPROM -> luu mac dinh
    saveConfigEEPROM();
  }
}

void applyGrowattSettings() {
  uint16_t pct = constrain(powerLimitPct, 0, 100);
  
  if (useMeterMode) {
    // Che do bien tan co gan Meter ngoai (Reg 122 & 123)
    if (fullGridMode) {
      node.writeSingleRegister(122, 0); // Tat bam tai -> Chay het CS PV
      delay(60);
      node.writeSingleRegister(123, 1000);
    } else {
      node.writeSingleRegister(122, 1); // Bat bam tai Meter + Du HL (0 - 100%)
      delay(60);
      node.writeSingleRegister(123, pct * 10);
    }
  } else {
    // Che do bien tan KHONG gan Meter (Dung cap Reg 2 & 3, luu RAM)
    uint16_t targetPct = fullGridMode ? 100 : pct;
    node.setTransmitBuffer(0, 0);
    node.setTransmitBuffer(1, targetPct);
    node.writeMultipleRegisters(2, 2);
  }
}

void readGrowattData() {
  uint8_t res1 = node.readInputRegisters(0, 41);
  if (res1 == node.ku8MBSuccess) {
    invStatus = node.getResponseBuffer(0);
    pvTotalW  = (((uint32_t)node.getResponseBuffer(1) << 16) | node.getResponseBuffer(2)) * 0.1;
    
    pv1V = node.getResponseBuffer(3) * 0.1;
    pv1I = node.getResponseBuffer(4) * 0.1;
    pv1W = (((uint32_t)node.getResponseBuffer(5) << 16) | node.getResponseBuffer(6)) * 0.1;
    
    pv2V = node.getResponseBuffer(7) * 0.1;
    pv2I = node.getResponseBuffer(8) * 0.1;
    pv2W = (((uint32_t)node.getResponseBuffer(9) << 16) | node.getResponseBuffer(10)) * 0.1;
    
    int32_t rawAc = ((int32_t)node.getResponseBuffer(35) << 16) | node.getResponseBuffer(36);
    acPowerW = rawAc * 0.1;
    gridHz   = node.getResponseBuffer(37) * 0.01;
    gridV    = node.getResponseBuffer(38) * 0.1;
    gridI    = node.getResponseBuffer(39) * 0.1;

    // Phat hien bien tan vua thuc day buoi sang (chuyen tu mat ket noi sang online)
    if (!invWasOnline) {
      invWasOnline = true;
      delay(100);
      applyGrowattSettings(); // Tu dong nap lai cai dat tu EEPROM xuong Growatt
    }
  } else {
    // Ban dem bien tan tat nguon -> danh dau de sang mai thuc day tu nap lai
    invStatus = 0;
    pvTotalW = 0; pv1W = 0; pv2W = 0; acPowerW = 0;
    invWasOnline = false;
  }
  delay(50);

  if (invWasOnline) {
    uint8_t res2 = node.readInputRegisters(53, 42);
    if (res2 == node.ku8MBSuccess) {
      todayKwh = (((uint32_t)node.getResponseBuffer(0) << 16) | node.getResponseBuffer(1)) * 0.1;
      totalKwh = (((uint32_t)node.getResponseBuffer(2) << 16) | node.getResponseBuffer(3)) * 0.1;
      invTemp  = node.getResponseBuffer(40) * 0.1;
    }
  }
}

String getJsonData() {
  String json = "{";
  json += "\"status\":" + String(invStatus) + ",";
  json += "\"online\":" + String(invWasOnline ? 1 : 0) + ",";
  json += "\"pv_w\":" + String(pvTotalW, 0) + ",";
  json += "\"pv1_w\":" + String(pv1W, 0) + ",\"pv1_v\":" + String(pv1V, 1) + ",\"pv1_i\":" + String(pv1I, 1) + ",";
  json += "\"pv2_w\":" + String(pv2W, 0) + ",\"pv2_v\":" + String(pv2V, 1) + ",\"pv2_i\":" + String(pv2I, 1) + ",";
  json += "\"ac_w\":" + String(acPowerW, 0) + ",\"grid_v\":" + String(gridV, 1) + ",\"grid_i\":" + String(gridI, 1) + ",\"grid_hz\":" + String(gridHz, 2) + ",";
  json += "\"today_kwh\":" + String(todayKwh, 1) + ",\"total_kwh\":" + String(totalKwh, 1) + ",\"temp\":" + String(invTemp, 1) + ",";
  json += "\"full_hl\":" + String(fullGridMode ? 1 : 0) + ",\"use_meter\":" + String(useMeterMode ? 1 : 0) + ",";
  json += "\"limit_pct\":" + String(powerLimitPct) + ",\"limit_w\":" + String(powerLimitPct * 50);
  json += "}";
  return json;
}

void handleRoot() {
  String html = R"rawliteral(
<!DOCTYPE html>
<html lang="vi">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>Growatt MIN 5000TL-X</title>
<style>
  body { font-family: Arial, sans-serif; background: #121826; color: #f1f5f9; margin: 0; padding: 12px; }
  .card { background: #1e293b; border-radius: 10px; padding: 14px; margin-bottom: 12px; box-shadow: 0 2px 6px rgba(0,0,0,0.3); }
  h2 { margin: 0 0 10px 0; font-size: 18px; color: #38bdf8; text-align: center; }
  h3 { margin: 0 0 8px 0; font-size: 14px; color: #94a3b8; border-bottom: 1px solid #334155; padding-bottom: 4px; }
  .grid { display: grid; grid-template-columns: 1fr 1fr; gap: 8px; }
  .box { background: #0f172a; padding: 10px; border-radius: 8px; text-align: center; }
  .val { font-size: 20px; font-weight: bold; color: #fbbf24; }
  .ac { color: #4ade80; }
  .lbl { font-size: 12px; color: #94a3b8; margin-top: 2px; }
  .row { display: flex; justify-content: space-between; padding: 5px 0; font-size: 14px; border-bottom: 1px dashed #334155; }
  input[type=number] { width: 72px; padding: 8px; border-radius: 6px; border: 1px solid #475569; background: #0f172a; color: #fff; font-size: 16px; text-align: center; }
  input[type=checkbox] { width: 20px; height: 20px; accent-color: #22c55e; cursor: pointer; }
  button { padding: 8px 16px; border: none; border-radius: 6px; font-weight: bold; cursor: pointer; font-size: 14px; background: #0284c7; color: #fff; }
  .mode-box { display: flex; align-items: center; gap: 10px; background: #0f172a; padding: 10px; border-radius: 8px; margin-bottom: 8px; cursor: pointer; }
  .watt-badge { color: #fbbf24; font-weight: bold; font-size: 15px; margin-left: 4px; }
</style>
</head>
<body>
  <h2>GROWATT MIN 5000TL-X LOCAL</h2>

  <div class="card">
    <div class="grid">
      <div class="box"><div class="val" id="pv_w">0 W</div><div class="lbl">Tong Cong Suat PV</div></div>
      <div class="box"><div class="val ac" id="ac_w">0 W</div><div class="lbl">Hoa Luoi AC</div></div>
      <div class="box"><div class="val ac" id="today_kwh">0.0 kWh</div><div class="lbl">San Luong Hom Nay</div></div>
      <div class="box"><div class="val" id="total_kwh">0.0 kWh</div><div class="lbl">Tong San Luong</div></div>
    </div>
  </div>

  <div class="card">
    <h3>DAN PIN MAT TROI (PV1 & PV2)</h3>
    <div class="row"><span>PV1 (Cong suat / Ap / Dong):</span><b id="pv1">0 W | 0.0 V | 0.0 A</b></div>
    <div class="row"><span>PV2 (Cong suat / Ap / Dong):</span><b id="pv2">0 W | 0.0 V | 0.0 A</b></div>
  </div>

  <div class="card">
    <h3>LUOI DIEN AC & NHIET DO</h3>
    <div class="row"><span>Dien Ap / Dong / Tan So:</span><b id="ac_detail">0.0 V | 0.0 A | 50.00 Hz</b></div>
    <div class="row"><span>Nhiet Do / Trang Thai:</span><b id="temp_st">0.0 C | Code: 0</b></div>
  </div>

  <div class="card">
    <h3>CHE DO HOA LUOI & BAM TAI (NHO EEPROM)</h3>
    <label class="mode-box">
      <input type="checkbox" id="chkFullHL" onchange="sendCtrl()">
      <div>
        <div style="font-weight:bold; color:#4ade80;">Bat Hoa Luoi (Chay het CS PV)</div>
        <div style="font-size:12px; color:#94a3b8;">Bo tich = Chay Bam Tai + Tuy chon CS</div>
      </div>
    </label>

    <label class="mode-box">
      <input type="checkbox" id="chkMeter" onchange="sendCtrl()">
      <div>
        <div style="font-weight:bold; color:#f1f5f9;">Su dung Meter ngoai (Reg 122/123)</div>
        <div style="font-size:12px; color:#94a3b8;">Bo tich = Bien tan khong gan Meter (Reg 3)</div>
      </div>
    </label>

    <div id="boxLimit" style="display:flex; align-items:center; justify-content:space-between; margin-top:10px;">
      <span>CS phat / du HL:</span>
      <div style="display:flex; align-items:center; gap:6px;">
        <input type="number" id="inpLimit" min="0" max="100" value="10" oninput="calcWatt()">
        <span>%</span>
        <span class="watt-badge" id="lblWatt">(500 W)</span>
        <button onclick="sendCtrl(true)">Luu</button>
      </div>
    </div>
  </div>

  <div style="text-align:center; font-size:13px; margin-top:6px;">
    <a href="/update" style="color:#38bdf8; text-decoration:none;">Cap nhat Firmware (OTA)</a>
  </div>

<script>
  function calcWatt() {
    let pct = Math.min(100, Math.max(0, parseInt(document.getElementById('inpLimit').value) || 0));
    document.getElementById('lblWatt').innerText = `(${pct * 50} W)`;
  }

  function updateUIState(isFull) {
    const box = document.getElementById('boxLimit');
    box.style.opacity = isFull ? '0.4' : '1';
    box.style.pointerEvents = isFull ? 'none' : 'auto';
  }

  function updateData() {
    fetch('/json').then(r => r.json()).then(d => {
      document.getElementById('pv_w').innerText = d.pv_w + ' W';
      document.getElementById('ac_w').innerText = d.ac_w + ' W';
      document.getElementById('today_kwh').innerText = d.today_kwh + ' kWh';
      document.getElementById('total_kwh').innerText = d.total_kwh + ' kWh';
      document.getElementById('pv1').innerText = `${d.pv1_w} W | ${d.pv1_v} V | ${d.pv1_i} A`;
      document.getElementById('pv2').innerText = `${d.pv2_w} W | ${d.pv2_v} V | ${d.pv2_i} A`;
      document.getElementById('ac_detail').innerText = `${d.grid_v} V | ${d.grid_i} A | ${d.grid_hz} Hz`;
      document.getElementById('temp_st').innerText = `${d.temp} C | Code: ${d.status}${d.online==0?' (Mat ket noi)':''}`;
      
      const chk = document.getElementById('chkFullHL');
      chk.checked = (d.full_hl === 1);
      document.getElementById('chkMeter').checked = (d.use_meter === 1);
      updateUIState(chk.checked);

      if (document.activeElement.id !== 'inpLimit') {
        document.getElementById('inpLimit').value = d.limit_pct;
        calcWatt();
      }
    });
  }

  function sendCtrl(showMsg) {
    const isFull = document.getElementById('chkFullHL').checked ? 1 : 0;
    const isMeter = document.getElementById('chkMeter').checked ? 1 : 0;
    const val = document.getElementById('inpLimit').value;
    updateUIState(isFull === 1);
    fetch(`/set?full=${isFull}&meter=${isMeter}&limit=${val}`).then(() => {
      if (showMsg) alert(`Da luu EEPROM: ${val}% (${val * 50}W)`);
    });
  }

  setInterval(updateData, 2000);
  updateData();
</script>
</body>
</html>
)rawliteral";
  server.send(200, "text/html", html);
}

void handleUpdatePage() {
  String html = R"rawliteral(
<!DOCTYPE html>
<html lang="vi">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>Nap Firmware OTA</title>
<style>
  body { font-family: Arial, sans-serif; background: #0f172a; color: #f8fafc; display: flex; justify-content: center; align-items: center; min-height: 90vh; margin: 0; padding: 16px; }
  .card { background: #1e293b; border-radius: 14px; padding: 22px; width: 100%; max-width: 380px; box-shadow: 0 8px 24px rgba(0,0,0,0.4); }
  h2 { margin: 0 0 10px 0; color: #38bdf8; font-size: 20px; }
  p { color: #94a3b8; font-size: 14px; line-height: 1.5; margin: 0 0 18px 0; }
  .file-box { background: #0f172a; border: 1px solid #334155; border-radius: 8px; padding: 10px; margin-bottom: 16px; }
  input[type=file] { color: #cbd5e1; font-size: 14px; width: 100%; }
  .btn { width: 100%; padding: 12px; border: none; border-radius: 8px; background: #10b981; color: #fff; font-size: 16px; font-weight: bold; cursor: pointer; }
  .btn:disabled { background: #475569; cursor: not-allowed; }
  .prog-wrap { display: none; margin-top: 16px; }
  .prog-bar { width: 100%; height: 22px; background: #0f172a; border-radius: 11px; overflow: hidden; border: 1px solid #334155; }
  .prog-fill { height: 100%; width: 0%; background: linear-gradient(90deg, #0ea5e9, #10b981); transition: width 0.2s; text-align: center; line-height: 22px; font-size: 12px; font-weight: bold; color: #fff; }
  .status { text-align: center; margin-top: 10px; font-size: 14px; color: #fbbf24; }
  .back { display: inline-block; margin-top: 18px; color: #38bdf8; text-decoration: none; font-size: 14px; }
</style>
</head>
<body>
  <div class="card">
    <h2>Nạp Firmware OTA (.bin)</h2>
    <p>Chọn file .bin rồi bấm Nạp lên ShineWiFi. Không tắt nguồn khi đang nạp.</p>
    <div class="file-box">
      <input type="file" id="firmwareFile" accept=".bin">
    </div>
    <button class="btn" id="btnUpload" onclick="uploadOTA()">Nạp .bin lên ShineWiFi</button>

    <div class="prog-wrap" id="progWrap">
      <div class="prog-bar"><div class="prog-fill" id="progFill">0%</div></div>
      <div class="status" id="statusText">Đang tải lên...</div>
    </div>

    <a href="/" class="back">&larr; Quay lại trang chính</a>
  </div>

<script>
  function uploadOTA() {
    const fileInput = document.getElementById('firmwareFile');
    if (!fileInput.files.length) { alert('Vui lòng chọn file .bin trước!'); return; }

    const file = fileInput.files[0];
    const formData = new FormData();
    formData.append('update', file);

    document.getElementById('btnUpload').disabled = true;
    document.getElementById('progWrap').style.display = 'block';

    const xhr = new XMLHttpRequest();
    xhr.open('POST', '/update', true);

    xhr.upload.onprogress = function(e) {
      if (e.lengthComputable) {
        const pct = Math.round((e.loaded / e.total) * 100);
        const fill = document.getElementById('progFill');
        fill.style.width = pct + '%';
        fill.innerText = pct + '%';
        if (pct === 100) {
          document.getElementById('statusText').innerText = 'Đang ghi bộ nhớ & khởi động lại...';
        }
      }
    };

    xhr.onload = function() {
      if (xhr.status === 200) {
        let sec = 7;
        const timer = setInterval(() => {
          document.getElementById('statusText').innerText = `Nạp thành công! Tự động về trang chính sau ${sec}s...`;
          sec--;
          if (sec < 0) {
            clearInterval(timer);
            window.location.href = '/';
          }
        }, 1000);
      } else {
        document.getElementById('statusText').innerText = 'Lỗi nạp OTA! Vui lòng thử lại.';
        document.getElementById('btnUpload').disabled = false;
      }
    };

    xhr.onerror = function() {
      document.getElementById('statusText').innerText = 'Mất kết nối trong lúc nạp!';
      document.getElementById('btnUpload').disabled = false;
    };

    xhr.send(formData);
  }
</script>
</body>
</html>
)rawliteral";
  server.send(200, "text/html", html);
}

void handleSet() {
  if (server.hasArg("full"))  fullGridMode  = (server.arg("full").toInt() == 1);
  if (server.hasArg("meter")) useMeterMode  = (server.arg("meter").toInt() == 1);
  if (server.hasArg("limit")) powerLimitPct = constrain(server.arg("limit").toInt(), 0, 100);
  
  saveConfigEEPROM();
  applyGrowattSettings();
  server.send(200, "application/json", "{\"ok\":1}");
}

void setup() {
  loadConfigEEPROM();
  rs485Serial.begin(9600);
  node.begin(1, rs485Serial);

  WiFi.mode(WIFI_AP_STA);
  WiFi.config(local_IP, gateway, subnet);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  WiFi.softAP(AP_SSID, AP_PASS);

  server.enableCORS(true);
  server.on("/", handleRoot);
  server.on("/json", []() { server.send(200, "application/json", getJsonData()); });
  server.on("/set", handleSet);

  server.on("/update", HTTP_GET, handleUpdatePage);
  server.on("/update", HTTP_POST, []() {
    server.sendHeader("Connection", "close");
    server.send(200, "text/plain", (Update.hasError()) ? "FAIL" : "OK");
    delay(500);
    ESP.restart();
  }, []() {
    HTTPUpload& upload = server.upload();
    if (upload.status == UPLOAD_FILE_START) {
      uint32_t maxSketchSpace = (ESP.getFreeSketchSpace() - 0x1000) & 0xFFFFF000;
      Update.begin(maxSketchSpace);
    } else if (upload.status == UPLOAD_FILE_WRITE) {
      Update.write(upload.buf, upload.currentSize);
    } else if (upload.status == UPLOAD_FILE_END) {
      Update.end(true);
    }
    yield();
  });

  server.begin();
}

void loop() {
  server.handleClient();
  if (millis() - lastRead >= 2000) {
    lastRead = millis();
    readGrowattData();
  }
}

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPUpdateServer.h>
#include <SoftwareSerial.h>
#include <ModbusMaster.h>

// --- CAU HINH WI-FI CHINH & WI-FI PHU DU PHONG ---
const char* WIFI_SSID = "TUAN BIEN";
const char* WIFI_PASS = "76767676";

const char* AP_SSID   = "Growatt-Shine-Phu";
const char* AP_PASS   = "12345678";

IPAddress local_IP(192, 168, 1, 15);
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);

// --- CAU HINH CHAN RS485 (GPIO0 = TX -> RXD, GPIO2 = RX -> TXD) ---
SoftwareSerial rs485Serial(2, 0); // RX = GPIO2 (LED xanh), TX = GPIO0 (IO0)
ModbusMaster node;

ESP8266WebServer server(80);
ESP8266HTTPUpdateServer httpUpdater;

// --- BIEN LUU THONG SO GROWATT ---
uint16_t invStatus = 0;
float pvTotalW = 0, pv1V = 0, pv1I = 0, pv1W = 0;
float pv2V = 0, pv2I = 0, pv2W = 0;
float acPowerW = 0, gridHz = 0, gridV = 0, gridI = 0;
float todayKwh = 0, totalKwh = 0, invTemp = 0;
uint16_t powerLimitPct = 100;
bool gridOnOff = true;
unsigned long lastRead = 0;

void readGrowattData() {
  // Doc khoi thanh ghi Input 0 -> 40 (41 thanh ghi)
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
  }
  delay(50);

  // Doc san luong ngay, tong san luong & nhiet do (thanh ghi 53 -> 94)
  uint8_t res2 = node.readInputRegisters(53, 42);
  if (res2 == node.ku8MBSuccess) {
    todayKwh = (((uint32_t)node.getResponseBuffer(0) << 16) | node.getResponseBuffer(1)) * 0.1;
    totalKwh = (((uint32_t)node.getResponseBuffer(2) << 16) | node.getResponseBuffer(3)) * 0.1;
    invTemp  = node.getResponseBuffer(40) * 0.1; // 53 + 40 = 93
  }
}

String getJsonData() {
  String json = "{";
  json += "\"status\":" + String(invStatus) + ",";
  json += "\"pv_w\":" + String(pvTotalW, 0) + ",";
  json += "\"pv1_w\":" + String(pv1W, 0) + ",\"pv1_v\":" + String(pv1V, 1) + ",\"pv1_i\":" + String(pv1I, 1) + ",";
  json += "\"pv2_w\":" + String(pv2W, 0) + ",\"pv2_v\":" + String(pv2V, 1) + ",\"pv2_i\":" + String(pv2I, 1) + ",";
  json += "\"ac_w\":" + String(acPowerW, 0) + ",\"grid_v\":" + String(gridV, 1) + ",\"grid_i\":" + String(gridI, 1) + ",\"grid_hz\":" + String(gridHz, 2) + ",";
  json += "\"today_kwh\":" + String(todayKwh, 1) + ",\"total_kwh\":" + String(totalKwh, 1) + ",\"temp\":" + String(invTemp, 1) + ",";
  json += "\"limit_pct\":" + String(powerLimitPct) + ",\"on_off\":" + String(gridOnOff ? 1 : 0);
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
  input[type=number] { width: 80px; padding: 8px; border-radius: 6px; border: 1px solid #475569; background: #0f172a; color: #fff; font-size: 16px; text-align: center; }
  button { padding: 8px 14px; border: none; border-radius: 6px; font-weight: bold; cursor: pointer; font-size: 14px; }
  .btn-save { background: #0284c7; color: #fff; }
  .btn-on { background: #16a34a; color: #fff; }
  .btn-off { background: #dc2626; color: #fff; }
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
    <h3>CAI DAT CONG SUAT HOA LUOI</h3>
    <div style="display:flex; align-items:center; justify-content:space-between; margin-bottom:10px;">
      <span>Gioi han phat (0-100%):</span>
      <div>
        <input type="number" id="inpLimit" min="0" max="100" value="100"> %
        <button class="btn-save" onclick="setLimit()">Luu</button>
      </div>
    </div>
    <div style="display:flex; align-items:center; justify-content:space-between;">
      <span>Trang thai phat luoi:</span>
      <div>
        <button class="btn-on" onclick="setPower(1)">BAT</button>
        <button class="btn-off" onclick="setPower(0)">TAT</button>
      </div>
    </div>
  </div>

  <div style="text-align:center; font-size:12px;">
    <a href="/update" style="color:#38bdf8;">Cap nhat Firmware (OTA)</a>
  </div>

<script>
  function updateData() {
    fetch('/json').then(r => r.json()).then(d => {
      document.getElementById('pv_w').innerText = d.pv_w + ' W';
      document.getElementById('ac_w').innerText = d.ac_w + ' W';
      document.getElementById('today_kwh').innerText = d.today_kwh + ' kWh';
      document.getElementById('total_kwh').innerText = d.total_kwh + ' kWh';
      document.getElementById('pv1').innerText = `${d.pv1_w} W | ${d.pv1_v} V | ${d.pv1_i} A`;
      document.getElementById('pv2').innerText = `${d.pv2_w} W | ${d.pv2_v} V | ${d.pv2_i} A`;
      document.getElementById('ac_detail').innerText = `${d.grid_v} V | ${d.grid_i} A | ${d.grid_hz} Hz`;
      document.getElementById('temp_st').innerText = `${d.temp} C | Code: ${d.status}`;
      if (document.activeElement.id !== 'inpLimit') {
        document.getElementById('inpLimit').value = d.limit_pct;
      }
    });
  }
  function setLimit() {
    let val = document.getElementById('inpLimit').value;
    fetch('/set?limit=' + val).then(() => alert('Da cai gioi han: ' + val + '%'));
  }
  function setPower(state) {
    fetch('/set?on=' + state).then(() => alert(state ? 'Da BAT phat luoi' : 'Da TAT phat luoi'));
  }
  setInterval(updateData, 2000);
  updateData();
</script>
</body>
</html>
)rawliteral";
  server.send(200, "text/html", html);
}

void handleSet() {
  if (server.hasArg("limit")) {
    uint16_t val = constrain(server.arg("limit").toInt(), 0, 100);
    if (node.writeSingleRegister(3, val) == node.ku8MBSuccess) {
      powerLimitPct = val;
    }
  }
  if (server.hasArg("on")) {
    uint16_t st = server.arg("on").toInt() ? 1 : 0;
    if (node.writeSingleRegister(0, st) == node.ku8MBSuccess) {
      gridOnOff = (st == 1);
    }
  }
  server.send(200, "application/json", "{\"ok\":1}");
}

void setup() {
  rs485Serial.begin(9600);
  node.begin(1, rs485Serial);

  WiFi.mode(WIFI_AP_STA);
  WiFi.config(local_IP, gateway, subnet);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  WiFi.softAP(AP_SSID, AP_PASS);

  // Mac dinh dua gioi han phat ve 100% khi khoi dong
  delay(500);
  node.writeSingleRegister(3, 100);

  server.on("/", handleRoot);
  server.on("/json", []() { server.send(200, "application/json", getJsonData()); });
  server.on("/set", handleSet);

  httpUpdater.setup(&server, "/update");
  server.begin();
}

void loop() {
  server.handleClient();
  if (millis() - lastRead >= 2000) {
    lastRead = millis();
    readGrowattData();
  }
}

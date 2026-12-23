#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPUpdateServer.h>

const char* WIFI_SSID = "TUAN BIEN";
const char* WIFI_PASS = "76767676";
const char* DATALOGGER_SN = "XGD4A454YG"; // SN in trên vỏ ShineWiFi-X
const float MAX_INVERTER_W = 5000.0;      // Công suất tối đa MIN 5000TL-X

IPAddress local_IP(192, 168, 1, 15);
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);

ESP8266WebServer server(80);
ESP8266HTTPUpdateServer httpUpdater;

#define LED_BLUE  0
#define LED_GREEN 2
#define LED_RED   16

uint32_t curBaud = 9600;
uint16_t rawRegs3000[60]; // Lưu nguyên bộ 60 thanh ghi 3000..3059 để đóng gói gửi lên App Growatt

struct GrowattData {
  bool ok = false;
  uint8_t proto = 0; // 1 = V1.20 (3000+), 2 = V3.05 (0..124)
  float pvW = 0;
  float vpv1 = 0, ipv1 = 0;
  float vpv2 = 0, ipv2 = 0;
  float acW = 0;
  float vac = 0, fac = 0;
  float tempC = 0;
  float eToday = 0;
  float eTotal = 0;
  int exportPct = 100;
  int exportWatt = 5000;
  uint32_t txCnt = 0, okCnt = 0;
  String lastDiag = "San sang";
  String cloudDiag = "Cho gui Cloud...";
} grw;

uint16_t modbusCRC(const uint8_t* buf, size_t len) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < len; i++) {
    crc ^= buf[i];
    for (int j = 0; j < 8; j++) {
      if (crc & 1) crc = (crc >> 1) ^ 0xA001;
      else crc >>= 1;
    }
  }
  return crc;
}

bool mbRead(uint8_t id, uint8_t func, uint16_t startReg, uint16_t count, uint16_t* outRegs) {
  while (Serial.available()) Serial.read();
  uint8_t req[8];
  req[0] = id;
  req[1] = func;
  req[2] = startReg >> 8;
  req[3] = startReg & 0xFF;
  req[4] = count >> 8;
  req[5] = count & 0xFF;
  uint16_t crc = modbusCRC(req, 6);
  req[6] = crc & 0xFF;
  req[7] = crc >> 8;

  grw.txCnt++;
  Serial.write(req, 8);
  Serial.flush();

  uint8_t rx[260];
  size_t idx = 0;
  size_t expected = 5 + count * 2;
  unsigned long t0 = millis();
  while (millis() - t0 < 450) {
    while (Serial.available() && idx < sizeof(rx)) {
      rx[idx++] = Serial.read();
      t0 = millis();
    }
    if (idx >= expected) break;
    delay(2);
  }
  if (idx < expected) return false;
  if (rx[0] != id || rx[1] != func || rx[2] != count * 2) return false;
  uint16_t rCrc = rx[expected - 2] | (rx[expected - 1] << 8);
  if (rCrc != modbusCRC(rx, expected - 2)) return false;

  for (uint16_t i = 0; i < count; i++) {
    outRegs[i] = (rx[3 + i * 2] << 8) | rx[4 + i * 2];
  }
  grw.okCnt++;
  return true;
}

bool mbWriteSingle(uint8_t id, uint16_t reg, uint16_t val) {
  while (Serial.available()) Serial.read();
  uint8_t req[8];
  req[0] = id;
  req[1] = 0x06;
  req[2] = reg >> 8;
  req[3] = reg & 0xFF;
  req[4] = val >> 8;
  req[5] = val & 0xFF;
  uint16_t crc = modbusCRC(req, 6);
  req[6] = crc & 0xFF;
  req[7] = crc >> 8;

  Serial.write(req, 8);
  Serial.flush();

  uint8_t rx[16];
  size_t idx = 0;
  unsigned long t0 = millis();
  while (millis() - t0 < 450) {
    while (Serial.available() && idx < sizeof(rx)) {
      rx[idx++] = Serial.read();
    }
    if (idx >= 8) break;
    delay(2);
  }
  if (idx < 8) return false;
  uint16_t rCrc = rx[6] | (rx[7] << 8);
  return (rCrc == modbusCRC(rx, 6) && rx[0] == id && rx[1] == 0x06);
}

void pollGrowatt() {
  uint16_t r[65];
  // Giao thuc V1.20 (MIN 5000TL-X / TL-XH: Reg 3000..3059)
  if (mbRead(1, 0x04, 3000, 60, r)) {
    memcpy(rawRegs3000, r, sizeof(rawRegs3000));
    grw.ok = true;
    grw.proto = 1;
    uint32_t pvRaw = ((uint32_t)r[1] << 16) | r[2];
    grw.pvW   = pvRaw * 0.1f;
    grw.vpv1  = r[3] * 0.1f;
    grw.ipv1  = r[4] * 0.1f;
    grw.vpv2  = r[7] * 0.1f;
    grw.ipv2  = r[8] * 0.1f;

    uint32_t acRaw = ((uint32_t)r[5] << 16) | r[6];
    if (acRaw == 0) acRaw = ((uint32_t)r[35] << 16) | r[36];
    grw.acW   = acRaw * 0.1f;

    // Sua doc tan so (r[37] hoac r[25])
    grw.fac   = (r[37] > 0 ? r[37] : r[25]) * 0.01f;
    grw.vac   = r[38] * 0.1f;

    uint32_t dayRaw = ((uint32_t)r[49] << 16) | r[50];
    uint32_t totRaw = ((uint32_t)r[53] << 16) | r[54];
    grw.eToday = dayRaw * 0.1f;
    grw.eTotal = totRaw * 0.1f;

    if (mbRead(1, 0x04, 3093, 2, r)) grw.tempC = r[0] * 0.1f;
    return;
  }

  // Giao thuc V3.05 (Reg 0..44)
  if (mbRead(1, 0x04, 0, 45, r)) {
    grw.ok = true;
    grw.proto = 2;
    uint32_t pvRaw = ((uint32_t)r[1] << 16) | r[2];
    grw.pvW   = pvRaw * 0.1f;
    grw.vpv1  = r[3] * 0.1f;
    grw.ipv1  = r[4] * 0.1f;
    grw.vpv2  = r[7] * 0.1f;
    grw.ipv2  = r[8] * 0.1f;
    uint32_t acRaw = ((uint32_t)r[11] << 16) | r[12];
    grw.acW   = acRaw * 0.1f;
    grw.fac   = r[13] * 0.01f;
    grw.vac   = r[14] * 0.1f;
    uint32_t dayRaw = ((uint32_t)r[26] << 16) | r[27];
    uint32_t totRaw = ((uint32_t)r[28] << 16) | r[29];
    grw.eToday = dayRaw * 0.1f;
    grw.eTotal = totRaw * 0.1f;
    grw.tempC  = r[32] * 0.1f;
    return;
  }

  curBaud = (curBaud == 9600) ? 115200 : 9600;
  Serial.begin(curBaud);
  grw.ok = false;
}

// --- HAM DONG GOI CHUAN SHINEWIFI-X DAY LEN SERVER GROWATT (APP SHINEPHONE) ---
void pushToGrowattApp() {
  if (WiFi.status() != WL_CONNECTED || !grw.ok) return;

  WiFiClient client;
  client.setTimeout(3000);
  if (!client.connect("growatt.com", 5279)) {
    grw.cloudDiag = "Cloud: Loi ket noi server";
    return;
  }

  // Dong goi Frame chuan Growatt Protocol V5/V6 (Function 0x04 - Data Record)
  uint8_t pkt[220];
  memset(pkt, 0, sizeof(pkt));
  
  // Header 8 byte
  pkt[0] = 0x00; pkt[1] = 0x01; // Packet ID
  pkt[2] = 0x00; pkt[3] = 0x05; // Protocol Version 5
  uint16_t payloadLen = 10 + 10 + 120; // SN(10) + InvSN(10) + 60 regs(120 bytes)
  pkt[4] = (payloadLen + 2) >> 8;
  pkt[5] = (payloadLen + 2) & 0xFF;
  pkt[6] = 0x01; // Unit ID
  pkt[7] = 0x04; // Function: Inverter Data

  // 10 byte Datalogger SN (XGD4A454YG)
  memcpy(&pkt[8], DATALOGGER_SN, 10);
  // 10 byte Inverter SN placeholder
  memcpy(&pkt[18], "MIN5000TLX", 10);

  // 120 byte du lieu thanh ghi 3000..3059
  for (int i = 0; i < 60; i++) {
    pkt[28 + i * 2] = rawRegs3000[i] >> 8;
    pkt[29 + i * 2] = rawRegs3000[i] & 0xFF;
  }

  size_t bodyLen = 28 + 120;
  uint16_t crc = modbusCRC(pkt, bodyLen);
  pkt[bodyLen] = crc & 0xFF;
  pkt[bodyLen + 1] = crc >> 8;

  client.write(pkt, bodyLen + 2);
  client.flush();
  delay(200);
  client.stop();
  grw.cloudDiag = "Cloud: Da gui len App OK";
}

void handleStatus() {
  String j = "{";
  j += "\"ok\":" + String(grw.ok ? "true" : "false") + ",";
  j += "\"proto\":" + String(grw.proto) + ",";
  j += "\"pvW\":" + String(grw.pvW, 1) + ",";
  j += "\"vpv1\":" + String(grw.vpv1, 1) + ",";
  j += "\"ipv1\":" + String(grw.ipv1, 1) + ",";
  j += "\"vpv2\":" + String(grw.vpv2, 1) + ",";
  j += "\"ipv2\":" + String(grw.ipv2, 1) + ",";
  j += "\"acW\":" + String(grw.acW, 1) + ",";
  j += "\"vac\":" + String(grw.vac, 1) + ",";
  j += "\"fac\":" + String(grw.fac, 2) + ",";
  j += "\"tempC\":" + String(grw.tempC, 1) + ",";
  j += "\"eToday\":" + String(grw.eToday, 1) + ",";
  j += "\"eTotal\":" + String(grw.eTotal, 1) + ",";
  j += "\"exportPct\":" + String(grw.exportPct) + ",";
  j += "\"exportWatt\":" + String(grw.exportWatt) + ",";
  j += "\"tx\":" + String(grw.txCnt) + ",";
  j += "\"rxOk\":" + String(grw.okCnt) + ",";
  j += "\"diag\":\"" + grw.lastDiag + "\",";
  j += "\"cloud\":\"" + grw.cloudDiag + "\"";
  j += "}";
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", j);
}

void handleSetLimit() {
  int pct = 100;
  int watt = 5000;
  if (server.hasArg("w")) {
    watt = constrain(server.arg("w").toInt(), 0, (int)MAX_INVERTER_W);
    pct = round((watt / MAX_INVERTER_W) * 100.0f);
  } else if (server.hasArg("pct")) {
    pct = constrain(server.arg("pct").toInt(), 0, 100);
    watt = (int)((pct / 100.0f) * MAX_INVERTER_W);
  } else {
    server.send(400, "text/plain", "Thieu tham so");
    return;
  }

  // Ghi vao thanh ghi 3 (hoac 123 / 3003 tuy doi may)
  bool ok = mbWriteSingle(1, 3, (uint16_t)pct);
  if (!ok) ok = mbWriteSingle(1, 123, (uint16_t)pct);
  if (ok) {
    grw.exportPct = pct;
    grw.exportWatt = watt;
    grw.lastDiag = "Da dat gioi han: " + String(watt) + "W (" + String(pct) + "%)";
    server.send(200, "text/plain", "OK");
  } else {
    grw.lastDiag = "Loi ghi gioi han phat";
    server.send(500, "text/plain", "FAIL");
  }
}

void handleReg() {
  uint8_t func = server.hasArg("f") ? server.arg("f").toInt() : 3;
  uint16_t reg = (uint16_t)strtol(server.arg("r").c_str(), NULL, 0);
  if (func == 6) {
    uint16_t val = (uint16_t)strtol(server.arg("v").c_str(), NULL, 0);
    bool ok = mbWriteSingle(1, reg, val);
    grw.lastDiag = ok ? ("Ghi OK Reg " + String(reg) + " = " + String(val)) : ("Ghi LOI Reg " + String(reg));
  } else {
    uint16_t val = 0;
    bool ok = mbRead(1, func, reg, 1, &val);
    grw.lastDiag = ok ? ("Doc Reg " + String(reg) + " [0x0" + String(func) + "] = " + String(val)) : ("Doc LOI Reg " + String(reg));
  }
  server.send(200, "text/plain", grw.lastDiag);
}

void handleRoot() {
  String h = R"rawliteral(<!DOCTYPE html><html lang="vi"><head><meta charset="UTF-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Growatt ShineWiFi-X Local</title>
<style>
body{margin:0;background:#0b1120;color:#f1f5f9;font-family:system-ui,sans-serif;padding:12px}
.card{background:#111827;border:1px solid #1f2937;border-radius:14px;padding:14px;margin-bottom:12px}
.row{display:flex;justify-content:space-between;align-items:center;gap:10px}
.grid{display:grid;grid-template-columns:1fr 1fr;gap:10px;margin-top:10px}
.box{background:#0f172a;padding:10px;border-radius:10px;border:1px solid #1e293b}
.lbl{font-size:12px;color:#94a3b8}.val{font-size:20px;font-weight:700;margin-top:4px;color:#38bdf8}
input,select,button{width:100%;box-sizing:border-box;padding:10px;border-radius:8px;border:1px solid #334155;background:#0f172a;color:#fff;font-size:14px;margin-top:6px}
button{background:#2563eb;border:none;font-weight:700;cursor:pointer}
</style></head><body>
<div class="card row"><div><b>Growatt ShineWiFi-X</b><div style="font-size:12px;color:#94a3b8">SN: XGD4A454YG · IP: 192.168.1.15</div></div><div id="st" style="font-weight:700;color:#22c55e">DANG KET NOI...</div></div>
<div class="card">
  <div class="grid">
    <div class="box"><div class="lbl">Công suất PV</div><div class="val" id="pvW" style="color:#facc15">0 W</div><div class="lbl" id="pvSub">PV1: -- | PV2: --</div></div>
    <div class="box"><div class="lbl">Công suất AC phát</div><div class="val" id="acW" style="color:#4ade80">0 W</div><div class="lbl" id="acSub">-- V · -- Hz</div></div>
    <div class="box"><div class="lbl">Hôm nay</div><div class="val" id="eDay">0.0 kWh</div></div>
    <div class="box"><div class="lbl">Tổng sản lượng</div><div class="val" id="eTot">0.0 kWh</div></div>
  </div>
</div>
<div class="card">
  <div style="font-weight:700;margin-bottom:4px">Giới hạn công suất phát (0 - 5000 W)</div>
  <div class="lbl">Đang đặt: <b id="curLim" style="color:#fbbf24">5000 W (100%)</b></div>
  <input type="number" id="wattIn" min="0" max="5000" step="50" placeholder="Nhập số Watt (VD: 2500)">
  <button onclick="setLim()">Gửi mức công suất xuống Growatt</button>
</div>
<div class="card">
  <div style="font-weight:700;margin-bottom:6px">Đọc / Ghi Thanh ghi Modbus Growatt</div>
  <div class="grid">
    <div><label class="lbl">Chức năng</label><select id="fn"><option value="3">0x03 - Đọc Holding</option><option value="4">0x04 - Đọc Input</option><option value="6">0x06 - Ghi 1 thanh ghi</option></select></div>
    <div><label class="lbl">Địa chỉ Reg (Dec/Hex)</label><input id="rg" value="3"></div>
  </div>
  <label class="lbl" style="display:block;margin-top:8px">Giá trị ghi (nếu chọn 0x06)</label><input id="vl" value="100">
  <button style="background:#0ea5e9;margin-top:10px" onclick="doReg()">Thực hiện lệnh thanh ghi</button>
  <div id="diag" style="font-size:12px;color:#fbbf24;margin-top:8px">Sẵn sàng</div>
  <div id="cloudSt" style="font-size:12px;color:#34d399;margin-top:4px">Cho gui Cloud...</div>
</div>
<div class="card"><a href="/update" style="display:block;text-align:center;color:#38bdf8;text-decoration:none;font-weight:700">Cập nhật Firmware OTA (.bin)</a></div>
<script>
function upd(){fetch('/api/status').then(r=>r.json()).then(d=>{
  document.getElementById('st').innerText=d.ok?('ONLINE (V'+d.proto+')'):'MAT KET NOI';
  document.getElementById('st').style.color=d.ok?'#22c55e':'#ef4444';
  document.getElementById('pvW').innerText=Math.round(d.pvW)+' W';
  document.getElementById('pvSub').innerText='PV1:'+d.vpv1+'V/'+d.ipv1+'A · PV2:'+d.vpv2+'V/'+d.ipv2+'A';
  document.getElementById('acW').innerText=Math.round(d.acW)+' W';
  document.getElementById('acSub').innerText=d.vac+'V · '+d.fac+'Hz · '+d.tempC+'°C';
  document.getElementById('eDay').innerText=d.eToday.toFixed(1)+' kWh';
  document.getElementById('eTot').innerText=d.eTotal.toFixed(1)+' kWh';
  document.getElementById('curLim').innerText=d.exportWatt+' W ('+d.exportPct+'%)';
  document.getElementById('diag').innerText=d.diag+' (TX:'+d.tx+' OK:'+d.rxOk+')';
  document.getElementById('cloudSt').innerText=d.cloud;
});}
function setLim(){let w=document.getElementById('wattIn').value;if(w!=='')fetch('/api/limit?w='+w).then(()=>upd());}
function doReg(){let f=document.getElementById('fn').value,r=encodeURIComponent(document.getElementById('rg').value),v=encodeURIComponent(document.getElementById('vl').value);fetch('/api/reg?f='+f+'&r='+r+'&v='+v).then(()=>upd());}
setInterval(upd,2000);upd();
</script></body></html>)rawliteral";
  server.send(200, "text/html", h);
}

unsigned long lastPoll = 0;
unsigned long lastCloud = 0;

void setup() {
  pinMode(LED_BLUE, OUTPUT);
  pinMode(LED_GREEN, OUTPUT);
  pinMode(LED_RED, OUTPUT);
  digitalWrite(LED_BLUE, HIGH);
  digitalWrite(LED_GREEN, HIGH);
  digitalWrite(LED_RED, LOW);

  Serial.begin(curBaud);
  delay(200);

  WiFi.mode(WIFI_STA);
  WiFi.config(local_IP, gateway, subnet);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
    digitalWrite(LED_BLUE, !digitalRead(LED_BLUE));
    delay(250);
  }

  if (WiFi.status() == WL_CONNECTED) {
    digitalWrite(LED_RED, HIGH);
    digitalWrite(LED_BLUE, LOW);
  }

  httpUpdater.setup(&server, "/update");
  server.on("/", handleRoot);
  server.on("/api/status", handleStatus);
  server.on("/api/limit", handleSetLimit);
  server.on("/api/reg", handleReg);
  server.begin();
}

void loop() {
  server.handleClient();
  if (millis() - lastPoll >= 2000) {
    lastPoll = millis();
    pollGrowatt();
    digitalWrite(LED_GREEN, grw.ok ? LOW : HIGH);
  }
  // Gui du lieu len App Growatt moi 60 giay
  if (millis() - lastCloud >= 60000) {
    lastCloud = millis();
    pushToGrowattApp();
  }
}

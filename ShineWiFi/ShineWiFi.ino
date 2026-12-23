#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPUpdateServer.h>
#include <ModbusMaster.h>

// ================= CẤU HÌNH MẠNG & SERIAL =================
const char* ssid = "TUAN BIEN";
const char* pass = "76767676";

// Đã điền sẵn mã SN từ tem ShineWiFi-X của bạn
const char* DATALOGGER_SN = "XGD4A454YG";
char inverterSN[11] = "0000000000"; // Sẽ tự động đọc từ máy Growatt

const char* GROWATT_SERVER = "growatt.com";
const int   GROWATT_PORT   = 5279;
// ==========================================================

ESP8266WebServer server(80);
ESP8266HTTPUpdateServer httpUpdater;
WiFiClient growattClient;
ModbusMaster node;

// Biến lưu thông số hoạt động
float pv1Volt = 0, pv1Curr = 0, pv2Volt = 0, pv2Curr = 0, pvPower = 0;
float acVolt = 0, acFreq = 0, acPower = 0, tempInv = 0;
float eToday = 0, eTotal = 0;
int limitPercent = 100;
bool snReadSuccess = false;
bool cloudOnline = false;

unsigned long lastPoll = 0, lastCloud = 0;
uint16_t rawRegs[65];

void preTransmission() {}
void postTransmission() {}

// Tính CRC16 Modbus chuẩn cho gói tin Growatt Cloud
uint16_t calcCRC(uint8_t *buf, int len) {
  uint16_t crc = 0xFFFF;
  for (int pos = 0; pos < len; pos++) {
    crc ^= (uint16_t)buf[pos];
    for (int i = 8; i != 0; i--) {
      if ((crc & 0x0001) != 0) { crc >>= 1; crc ^= 0xA001; }
      else crc >>= 1;
    }
  }
  return crc;
}

// Tự động đọc mã Serial Number của biến tần Growatt (Holding Register 23..27)
void readInverterSN() {
  if (snReadSuccess) return;
  uint8_t res = node.readHoldingRegisters(23, 5);
  if (res == node.ku8MBSuccess) {
    for (int i = 0; i < 5; i++) {
      uint16_t reg = node.getResponseBuffer(i);
      inverterSN[i * 2]     = (reg >> 8) & 0xFF;
      inverterSN[i * 2 + 1] = reg & 0xFF;
    }
    inverterSN[10] = '\0';
    // Kiểm tra ký tự hợp lệ
    if (inverterSN[0] >= '0' && inverterSN[0] <= 'Z') {
      snReadSuccess = true;
    }
  }
}

// Đọc toàn bộ dữ liệu vận hành từ biến tần Growatt
void readGrowatt() {
  readInverterSN();

  uint8_t res = node.readInputRegisters(0, 60);
  if (res == node.ku8MBSuccess) {
    for (int i = 0; i < 60; i++) rawRegs[i] = node.getResponseBuffer(i);

    pvPower = ((uint32_t)rawRegs[1] << 16 | rawRegs[2]) * 0.1;
    pv1Volt = rawRegs[3] * 0.1;
    pv1Curr = rawRegs[4] * 0.1;
    pv2Volt = rawRegs[7] * 0.1;
    pv2Curr = rawRegs[8] * 0.1;

    acPower = ((uint32_t)rawRegs[35] << 16 | rawRegs[36]) * 0.1;
    acFreq  = rawRegs[37] * 0.01;
    acVolt  = rawRegs[38] * 0.1;

    eToday  = ((uint32_t)rawRegs[53] << 16 | rawRegs[54]) * 0.1;
    eTotal  = ((uint32_t)rawRegs[55] << 16 | rawRegs[56]) * 0.1;
  }

  // Đọc thêm nhiệt độ biến tần tại Input Register 93
  if (node.readInputRegisters(93, 1) == node.ku8MBSuccess) {
    tempInv = node.getResponseBuffer(0) * 0.1;
  }
}

// Đóng gói và gửi dữ liệu lên máy chủ Growatt ShinePhone
void sendToGrowattCloud() {
  if (!snReadSuccess) return; // Chờ đọc được SN máy mới gửi

  if (!growattClient.connected()) {
    if (!growattClient.connect(GROWATT_SERVER, GROWATT_PORT)) {
      cloudOnline = false;
      return;
    }
  }

  uint8_t pkt[256];
  int idx = 0;
  pkt[idx++] = 0x00; pkt[idx++] = 0x01; // Packet ID
  pkt[idx++] = 0x00; pkt[idx++] = 0x05; // Protocol Version 5
  pkt[idx++] = 0x00; pkt[idx++] = 0x9B; // Length (155 bytes)
  pkt[idx++] = 0x01; // Unit ID
  pkt[idx++] = 0x04; // Function: Data Report

  // Ghi Datalogger SN (10 bytes)
  for (int i = 0; i < 10; i++) pkt[idx++] = (i < strlen(DATALOGGER_SN)) ? DATALOGGER_SN[i] : 0x00;
  // Ghi Inverter SN tự động đọc được (10 bytes)
  for (int i = 0; i < 10; i++) pkt[idx++] = inverterSN[i];

  // 15 bytes đệm mặc định
  for (int i = 0; i < 15; i++) pkt[idx++] = 0x00;

  // Đẩy 60 thanh ghi dữ liệu (120 bytes)
  for (int i = 0; i < 60; i++) {
    pkt[idx++] = (rawRegs[i] >> 8) & 0xFF;
    pkt[idx++] = rawRegs[i] & 0xFF;
  }

  uint16_t crc = calcCRC(pkt, idx);
  pkt[idx++] = crc & 0xFF;
  pkt[idx++] = (crc >> 8) & 0xFF;

  if (growattClient.write(pkt, idx) > 0) {
    cloudOnline = true;
  } else {
    cloudOnline = false;
  }
}

// Cổng JSON API cho ESP32 chính (192.168.1.2) hút dữ liệu sang
void handleApiData() {
  String json = "{";
  json += "\"sn_inv\":\"" + String(inverterSN) + "\",";
  json += "\"cloud\":" + String(cloudOnline ? "true" : "false") + ",";
  json += "\"pv_w\":" + String(pvPower, 1) + ",";
  json += "\"pv1_v\":" + String(pv1Volt, 1) + ",";
  json += "\"pv1_a\":" + String(pv1Curr, 1) + ",";
  json += "\"pv2_v\":" + String(pv2Volt, 1) + ",";
  json += "\"pv2_a\":" + String(pv2Curr, 1) + ",";
  json += "\"ac_w\":" + String(acPower, 1) + ",";
  json += "\"ac_v\":" + String(acVolt, 1) + ",";
  json += "\"ac_hz\":" + String(acFreq, 2) + ",";
  json += "\"temp\":" + String(tempInv, 1) + ",";
  json += "\"today_kwh\":" + String(eToday, 1) + ",";
  json += "\"total_kwh\":" + String(eTotal, 1) + ",";
  json += "\"limit\":" + String(limitPercent);
  json += "}";
  server.send(200, "application/json", json);
}

// Giao diện Web nội bộ trực quan (192.168.1.15)
void handleRoot() {
  if (server.hasArg("limit")) {
    limitPercent = constrain(server.arg("limit").toInt(), 0, 100);
    node.writeSingleRegister(3, limitPercent);
  }

  String html = "<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>";
  html += "<title>Growatt Monitor</title><style>";
  html += "body{background:#0b1120;color:#f8fafc;font-family:sans-serif;margin:0;padding:16px}";
  html += ".box{background:#1e293b;border-radius:12px;padding:16px;margin-bottom:12px;border:1px solid #334155}";
  html += ".grid{display:grid;grid-template-columns:1fr 1fr;gap:12px}";
  html += ".val{font-size:24px;font-weight:bold;color:#38bdf8;margin:4px 0}";
  html += ".sub{font-size:12px;color:#94a3b8}";
  html += "input[type=range]{width:100%;margin:10px 0}";
  html += "button{background:#0284c7;color:#fff;border:none;padding:10px 16px;border-radius:8px;width:100%;font-weight:bold;font-size:15px}";
  html += "</style></head><body>";

  html += "<div class='box'><b>Growatt ShineWiFi-X</b><div class='sub'>Logger SN: " + String(DATALOGGER_SN) + " | Inv SN: " + String(inverterSN) + "</div>";
  html += "<div class='sub'>App ShinePhone: <b style='color:" + String(cloudOnline ? "#4ade80'>ĐÃ KẾT NỐI" : "#facc15'>ĐANG CHỜ GỬI") + "</b></div></div>";

  html += "<div class='grid'>";
  html += "<div class='box'><div class='sub'>Công suất PV</div><div class='val' style='color:#facc15'>" + String(pvPower, 0) + " W</div><div class='sub'>PV1: " + String(pv1Volt, 1) + "V / " + String(pv1Curr, 1) + "A</div></div>";
  html += "<div class='box'><div class='sub'>Công suất AC phát</div><div class='val' style='color:#4ade80'>" + String(acPower, 0) + " W</div><div class='sub'>" + String(acVolt, 1) + "V • " + String(acFreq, 1) + "Hz • " + String(tempInv, 1) + "°C</div></div>";
  html += "<div class='box'><div class='sub'>Hôm nay</div><div class='val'>" + String(eToday, 1) + " kWh</div></div>";
  html += "<div class='box'><div class='sub'>Tổng sản lượng</div><div class='val'>" + String(eTotal, 1) + " kWh</div></div>";
  html += "</div>";

  html += "<div class='box'><form method='GET'><div>Giới hạn công suất phát: <b id='lbl'>" + String(limitPercent) + "%</b></div>";
  html += "<input type='range' name='limit' min='0' max='100' value='" + String(limitPercent) + "' oninput=\"document.getElementById('lbl').innerText=this.value+'%'\">";
  html += "<button type='submit'>Gửi mức giới hạn xuống Growatt</button></form></div>";

  html += "<div style='text-align:center'><a href='/update' style='color:#64748b;font-size:13px'>Cập nhật Firmware (OTA)</a></div>";
  html += "</body></html>";
  server.send(200, "text/html", html);
}

void setup() {
  Serial.begin(9600);
  node.begin(1, Serial);
  node.preTransmission(preTransmission);
  node.postTransmission(postTransmission);

  IPAddress ip(192, 168, 1, 15);
  IPAddress gw(192, 168, 1, 1);
  IPAddress sn(255, 255, 255, 0);
  IPAddress dns(8, 8, 8, 8); // Cần DNS để phân giải tên miền growatt.com
  WiFi.mode(WIFI_STA);
  WiFi.config(ip, gw, sn, dns);
  WiFi.begin(ssid, pass);

  while (WiFi.status() != WL_CONNECTED) delay(500);

  httpUpdater.setup(&server, "/update"); // Mở cổng nạp OTA tại http://192.168.1
  server.on("/", handleRoot);
  server.on("/api/data", handleApiData);
  server.begin();

  // Đọc và gửi ngay lần đầu khi khởi động
  readGrowatt();
  sendToGrowattCloud();
}

void loop() {
  server.handleClient();

  if (millis() - lastPoll > 3000) {
    lastPoll = millis();
    readGrowatt();
  }

  if (millis() - lastCloud > 60000) {
    lastCloud = millis();
    sendToGrowattCloud();
  }
}

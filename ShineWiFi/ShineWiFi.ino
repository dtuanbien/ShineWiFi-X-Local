#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPUpdateServer.h>
#include <ModbusMaster.h>

// ================= CẤU HÌNH MẠNG & SERIAL =================
const char* ssid = "TUAN BIEN";
const char* pass = "76767676";

const char* DATALOGGER_SN = "XGD4A454YG";
char inverterSN[11] = "0000000000";

const char* GROWATT_SERVER = "growatt.com";
const int   GROWATT_PORT   = 5279;

// Đèn LED trên mạch này sáng ở mức CAO (HIGH = Sáng, LOW = Tắt)
#define LED_RED   16 // LED1: Đỏ (Lỗi / Mất kết nối)
#define LED_GREEN 0  // LED2: Xanh lá (Wi-Fi OK)
#define LED_BLUE  2  // LED3: Xanh dương (Nháy khi đọc Modbus / Gửi Cloud)
// ==========================================================

ESP8266WebServer server(80);
ESP8266HTTPUpdateServer httpUpdater;
WiFiClient growattClient;
ModbusMaster node;

float pv1Volt = 0, pv1Curr = 0, pv2Volt = 0, pv2Curr = 0, pvPower = 0;
float acVolt = 0, acFreq = 0, acPower = 0, tempInv = 0;
float eToday = 0, eTotal = 0;
int limitPercent = 100;
bool snReadSuccess = false;
bool cloudOnline = false;
int modbusOkCount = 0;
int modbusErrCount = 0;
long currentBaud = 115200; // Chuẩn mặc định của chip USB Exar XR21B1411 trên ShineWiFi-X

unsigned long lastPoll = 0, lastCloud = 0;
uint16_t rawRegs[65];

void preTransmission() {}
void postTransmission() {}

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

void readInverterSN() {
  if (snReadSuccess) return;
  if (node.readHoldingRegisters(23, 5) == node.ku8MBSuccess) {
    for (int i = 0; i < 5; i++) {
      uint16_t reg = node.getResponseBuffer(i);
      inverterSN[i * 2]     = (reg >> 8) & 0xFF;
      inverterSN[i * 2 + 1] = reg & 0xFF;
    }
    inverterSN[10] = '\0';
    if (inverterSN[0] >= '0' && inverterSN[0] <= 'Z') {
      snReadSuccess = true;
    }
  }
}

void readGrowatt() {
  readInverterSN();

  uint8_t res = node.readInputRegisters(0, 45);
  if (res == node.ku8MBSuccess) {
    modbusOkCount++;
    digitalWrite(LED_RED, LOW);    // Tắt đèn đỏ
    digitalWrite(LED_BLUE, HIGH);  // Chớp sáng đèn xanh dương

    for (int i = 0; i < 45; i++) rawRegs[i] = node.getResponseBuffer(i);

    pvPower = ((uint32_t)rawRegs[1] << 16 | rawRegs[2]) * 0.1;
    pv1Volt = rawRegs[3] * 0.1;
    pv1Curr = rawRegs[4] * 0.1;
    pv2Volt = rawRegs[7] * 0.1;
    pv2Curr = rawRegs[8] * 0.1;

    acPower = ((uint32_t)rawRegs[11] << 16 | rawRegs[12]) * 0.1;
    acFreq  = rawRegs[13] * 0.01;
    acVolt  = rawRegs[14] * 0.1;

    if (acPower == 0 && rawRegs[35] > 0) {
      acPower = ((uint32_t)rawRegs[35] << 16 | rawRegs[36]) * 0.1;
      acFreq  = rawRegs[37] * 0.01;
      acVolt  = rawRegs[38] * 0.1;
    }

    eToday = ((uint32_t)rawRegs[26] << 16 | rawRegs[27]) * 0.1;
    eTotal = ((uint32_t)rawRegs[28] << 16 | rawRegs[29]) * 0.1;
    if (eTotal == 0) {
      if (node.readInputRegisters(53, 4) == node.ku8MBSuccess) {
        eToday = ((uint32_t)node.getResponseBuffer(0) << 16 | node.getResponseBuffer(1)) * 0.1;
        eTotal = ((uint32_t)node.getResponseBuffer(2) << 16 | node.getResponseBuffer(3)) * 0.1;
      }
    }

    tempInv = rawRegs[32] * 0.1;
    if (tempInv == 0 || tempInv > 100) {
      if (node.readInputRegisters(93, 1) == node.ku8MBSuccess) {
        tempInv = node.getResponseBuffer(0) * 0.1;
      }
    }

    delay(60);
    digitalWrite(LED_BLUE, LOW); // Tắt đèn xanh dương sau khi chớp
  } else {
    modbusErrCount++;
    digitalWrite(LED_RED, HIGH);  // Sáng đèn đỏ báo lỗi Modbus

    // Tự động luân phiên thử cả 115200 và 9600 nếu chưa kết nối được
    if (modbusOkCount == 0 && modbusErrCount % 2 == 0) {
      currentBaud = (currentBaud == 115200) ? 9600 : 115200;
      Serial.end();
      delay(100);
      Serial.begin(currentBaud);
    }
  }
}

void sendToGrowattCloud() {
  if (modbusOkCount == 0) return;

  if (!growattClient.connected()) {
    if (!growattClient.connect(GROWATT_SERVER, GROWATT_PORT)) {
      cloudOnline = false;
      return;
    }
  }

  digitalWrite(LED_BLUE, HIGH);

  uint8_t pkt[256];
  int idx = 0;
  pkt[idx++] = 0x00; pkt[idx++] = 0x01;
  pkt[idx++] = 0x00; pkt[idx++] = 0x05;
  pkt[idx++] = 0x00; pkt[idx++] = 0x9B;
  pkt[idx++] = 0x01;
  pkt[idx++] = 0x04;

  for (int i = 0; i < 10; i++) pkt[idx++] = (i < strlen(DATALOGGER_SN)) ? DATALOGGER_SN[i] : 0x00;
  for (int i = 0; i < 10; i++) pkt[idx++] = inverterSN[i];
  for (int i = 0; i < 15; i++) pkt[idx++] = 0x00;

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

  delay(80);
  digitalWrite(LED_BLUE, LOW);
}

void handleApiData() {
  String json = "{";
  json += "\"sn_inv\":\"" + String(inverterSN) + "\",";
  json += "\"cloud\":" + String(cloudOnline ? "true" : "false") + ",";
  json += "\"modbus_ok\":" + String(modbusOkCount) + ",";
  json += "\"pv_w\":" + String(pvPower, 1) + ",";
  json += "\"pv1_v\":" + String(pv1Volt, 1) + ",";
  json += "\"pv1_a\":" + String(pv1Curr, 1) + ",";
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
  html += "<div class='sub'>Modbus OK: <b style='color:#4ade80'>" + String(modbusOkCount) + "</b> (Lỗi: " + String(modbusErrCount) + " | Baud: " + String(currentBaud) + ")</div>";
  html += "<div class='sub'>App ShinePhone: <b style='color:" + String(cloudOnline ? "#4ade80'>ĐÃ GỬI" : "#facc15'>ĐANG CHỜ") + "</b></div></div>";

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
  // Khởi tạo 3 đèn LED (Mức HIGH = Sáng, LOW = Tắt)
  pinMode(LED_RED, OUTPUT);
  pinMode(LED_GREEN, OUTPUT);
  pinMode(LED_BLUE, OUTPUT);
  digitalWrite(LED_RED, HIGH);  // Sáng đỏ lúc khởi động
  digitalWrite(LED_GREEN, LOW);
  digitalWrite(LED_BLUE, LOW);

  // QUAN TRỌNG: Đánh thức chip USB Exar XR21B1411 trên ShineWiFi-X bằng mức HIGH ở GPIO14
  pinMode(14, OUTPUT);
  digitalWrite(14, HIGH);
  delay(200);

  // Mở cổng UART0 mặc định (GPIO1/GPIO3) ở 115200 (chuẩn của chip Exar)
  Serial.begin(currentBaud);
  delay(200);

  node.begin(1, Serial);
  node.preTransmission(preTransmission);
  node.postTransmission(postTransmission);

  IPAddress ip(192, 168, 1, 15);
  IPAddress gw(192, 168, 1, 1);
  IPAddress sn(255, 255, 255, 0);
  IPAddress dns(8, 8, 8, 8);
  WiFi.mode(WIFI_STA);
  WiFi.config(ip, gw, sn, dns);
  WiFi.begin(ssid, pass);

  while (WiFi.status() != WL_CONNECTED) delay(500);

  // Đã có Wi-Fi: Tắt đèn đỏ, bật sáng đèn xanh lá
  digitalWrite(LED_RED, LOW);
  digitalWrite(LED_GREEN, HIGH);

  httpUpdater.setup(&server, "/update");
  server.on("/", handleRoot);
  server.on("/api/data", handleApiData);
  server.begin();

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

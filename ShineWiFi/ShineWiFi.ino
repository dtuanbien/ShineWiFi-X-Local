#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <SoftwareSerial.h>
#include <EEPROM.h>
#include <time.h>
#include <Updater.h>

const char* WIFI_SSID = "TUAN BIEN";
const char* WIFI_PASS = "76767676";

const char* AP_SSID = "Growatt-Shine";
const char* AP_PASS = "12345678";

IPAddress local_IP(192, 168, 1, 15);
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);
IPAddress primaryDNS(8, 8, 8, 8);
IPAddress secondaryDNS(1, 1, 1, 1);

#define RS485_RX_PIN 2
#define RS485_TX_PIN 0
#define RS485_DE_RE_PIN -1 // Doi thanh chan GPIO neu dung MAX485 co DE/RE
#define MODBUS_SLAVE_ID 1
#define LED_RED 16

SoftwareSerial rs485Serial(RS485_RX_PIN, RS485_TX_PIN);
ESP8266WebServer server(80);

unsigned long lastPoll = 0;
unsigned long lastSaveHist = 0;
bool needSaveHist = false;
uint8_t failStreak = 0;

bool grwOk = false, prevGrwOk = false;
uint16_t grwStatus = 0;
float pvW = 0, pv1W = 0, vpv1 = 0, ipv1 = 0, pv2W = 0, vpv2 = 0, ipv2 = 0;
float acW = 0, vac = 0, iac = 0, fac = 0, tempC = 0, eToday = 0, eTotal = 0;
bool fullExport = false, useMeter = true;
int limitPct = 10;
String diagMsg = "San sang";

struct SavedData {
  uint8_t magic;
  uint8_t full;
  uint8_t meter;
  uint8_t pct;
  uint8_t savedMonth;
  uint16_t savedYear;
  uint32_t monthStartTotal10;
  uint32_t lastTotal10;
  uint16_t dayKwh10[31];
  uint16_t monthKwh10[12];
};

SavedData store;

void setRs485Tx(bool txEnable) {
  if (RS485_DE_RE_PIN >= 0) {
    digitalWrite(RS485_DE_RE_PIN, txEnable ? HIGH : LOW);
    delayMicroseconds(200);
  }
}

void commitStore(bool reinitSerial = false) {
  EEPROM.put(0, store);
  EEPROM.commit();
  if (reinitSerial) {
    rs485Serial.begin(9600);
    rs485Serial.listen();
  }
}

void initStore() {
  EEPROM.begin(512);
  EEPROM.get(0, store);
  if (store.magic != 0xAA || store.pct > 100) {
    uint8_t oldFull = (store.pct <= 100) ? store.full : 0;
    uint8_t oldMeter = (store.pct <= 100) ? store.meter : 1;
    uint8_t oldPct = (store.pct <= 100) ? store.pct : 10;

    memset(&store, 0, sizeof(store));
    store.magic = 0xAA;
    store.full = oldFull;
    store.meter = oldMeter;
    store.pct = oldPct;
    store.savedMonth = 1;
    store.savedYear = 2027;
    store.dayKwh10[0] = 31;
    store.monthKwh10[0] = 31;
    store.lastTotal10 = 256204;
    store.monthStartTotal10 = 256173;
    commitStore(false);
  }
  fullExport = (store.full == 1);
  useMeter = (store.meter == 1);
  limitPct = store.pct;
}

void updateDayAndMonth(float todayVal, float totalVal) {
  if (!grwOk || todayVal < 0) return;
  uint16_t val10 = (uint16_t)round(todayVal * 10.0f);
  uint32_t tot10 = (uint32_t)round(totalVal * 10.0f);

  time_t now = time(nullptr);
  if (now < 1700000000) return;

  struct tm* ti = localtime(&now);
  uint8_t d = ti->tm_mday;
  uint8_t m = ti->tm_mon + 1;
  uint16_t y = ti->tm_year + 1900;

  if (d < 1 || d > 31 || m < 1 || m > 12) return;

  bool changed = false;

  if (tot10 > store.lastTotal10) {
    store.lastTotal10 = tot10;
    changed = true;
  }

  if (store.savedYear != 0 && store.savedYear != y) {
    memset(store.monthKwh10, 0, sizeof(store.monthKwh10));
    changed = true;
  }

  if (store.savedMonth != m || store.savedYear != y) {
    memset(store.dayKwh10, 0, sizeof(store.dayKwh10));
    store.savedMonth = m;
    store.savedYear = y;
    store.monthStartTotal10 = (tot10 >= val10) ? (tot10 - val10) : tot10;
    changed = true;
  } else if (tot10 > 0 && (store.monthStartTotal10 == 0 || tot10 < store.monthStartTotal10)) {
    store.monthStartTotal10 = (tot10 >= val10) ? (tot10 - val10) : tot10;
    changed = true;
  }

  if (val10 > store.dayKwh10[d - 1]) {
    store.dayKwh10[d - 1] = val10;
    changed = true;
  }

  if (tot10 >= store.monthStartTotal10 && store.monthStartTotal10 > 0) {
    uint32_t curMon10 = tot10 - store.monthStartTotal10;
    if (curMon10 > 65535) curMon10 = 65535;
    if ((uint16_t)curMon10 > store.monthKwh10[m - 1]) {
      store.monthKwh10[m - 1] = (uint16_t)curMon10;
      changed = true;
    }
  }

  if (changed && (millis() - lastSaveHist >= 600000UL || lastSaveHist == 0)) {
    lastSaveHist = millis();
    needSaveHist = true;
  }
}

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

bool mbReadOnce(uint8_t id, uint8_t func, uint16_t startReg, uint16_t count, uint16_t* outRegs) {
  rs485Serial.listen();
  while (rs485Serial.available()) rs485Serial.read();

  uint8_t req[8] = {
    id, func,
    (uint8_t)(startReg >> 8), (uint8_t)(startReg & 0xFF),
    (uint8_t)(count >> 8), (uint8_t)(count & 0xFF),
    0, 0
  };
  uint16_t crc = modbusCRC(req, 6);
  req[6] = crc & 0xFF;
  req[7] = crc >> 8;

  setRs485Tx(true);
  rs485Serial.write(req, 8);
  rs485Serial.flush();
  delay(2);
  setRs485Tx(false);

  uint8_t rx[260];
  size_t idx = 0;
  size_t expected = 5 + count * 2;
  unsigned long t0 = millis();
  while (millis() - t0 < 850) {
    while (rs485Serial.available() && idx < sizeof(rx)) {
      rx[idx++] = rs485Serial.read();
      t0 = millis();
    }
    if (idx >= expected) break;
    server.handleClient();
    yield();
  }
  if (idx < expected) return false;
  if (rx[0] != id || rx[1] != func || rx[2] != count * 2) return false;
  uint16_t rCrc = rx[expected - 2] | (rx[expected - 1] << 8);
  if (rCrc != modbusCRC(rx, expected - 2)) return false;

  for (uint16_t i = 0; i < count; i++) {
    outRegs[i] = (rx[3 + i * 2] << 8) | rx[4 + i * 2];
  }
  return true;
}

bool mbRead(uint8_t id, uint8_t func, uint16_t startReg, uint16_t count, uint16_t* outRegs) {
  if (mbReadOnce(id, func, startReg, count, outRegs)) return true;
  delay(80);
  return mbReadOnce(id, func, startReg, count, outRegs);
}

bool mbWriteSingle(uint8_t id, uint16_t reg, uint16_t val) {
  rs485Serial.listen();
  while (rs485Serial.available()) rs485Serial.read();

  uint8_t req[8] = {
    id, 0x06,
    (uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF),
    (uint8_t)(val >> 8), (uint8_t)(val & 0xFF),
    0, 0
  };
  uint16_t crc = modbusCRC(req, 6);
  req[6] = crc & 0xFF;
  req[7] = crc >> 8;

  setRs485Tx(true);
  rs485Serial.write(req, 8);
  rs485Serial.flush();
  delay(2);
  setRs485Tx(false);

  uint8_t rx[16];
  size_t idx = 0;
  unsigned long t0 = millis();
  while (millis() - t0 < 850) {
    while (rs485Serial.available() && idx < sizeof(rx)) {
      rx[idx++] = rs485Serial.read();
      t0 = millis();
    }
    if (idx >= 8) break;
    server.handleClient();
    yield();
  }
  if (idx < 8) return false;
  uint16_t rCrc = rx[6] | (rx[7] << 8);
  return (rCrc == modbusCRC(rx, 6) && rx[0] == id && rx[1] == 0x06);
}

bool applySavedToGrowatt() {
  bool ok = true;
  if (useMeter) {
    ok &= mbWriteSingle(MODBUS_SLAVE_ID, 122, fullExport ? 0 : 1);
    delay(70);
    ok &= mbWriteSingle(MODBUS_SLAVE_ID, 123, fullExport ? 1000 : (uint16_t)(limitPct * 10));
    delay(70);
    ok &= mbWriteSingle(MODBUS_SLAVE_ID, 3, 100);
  } else {
    mbWriteSingle(MODBUS_SLAVE_ID, 122, 0);
    delay(70);
    ok &= mbWriteSingle(MODBUS_SLAVE_ID, 3, fullExport ? 100 : (uint16_t)limitPct);
  }
  return ok;
}

void pollGrowatt() {
  uint16_t r1[43] = {0};
  uint16_t r2[14] = {0};
  uint16_t rT[2] = {0};

  if (mbRead(MODBUS_SLAVE_ID, 0x04, 0, 43, r1) && mbRead(MODBUS_SLAVE_ID, 0x04, 43, 14, r2)) {
    failStreak = 0;
    grwOk = true;
    grwStatus = r1[0];

    uint32_t pvRaw = ((uint32_t)r1[1] << 16) | r1[2];
    pvW = pvRaw * 0.1f;
    vpv1 = r1[3] * 0.1f;
    ipv1 = r1[4] * 0.1f;
    uint32_t pv1Raw = ((uint32_t)r1[5] << 16) | r1[6];
    pv1W = (pv1Raw > 0) ? (pv1Raw * 0.1f) : (vpv1 * ipv1);

    vpv2 = r1[7] * 0.1f;
    ipv2 = r1[8] * 0.1f;
    uint32_t pv2Raw = ((uint32_t)r1[9] << 16) | r1[10];
    pv2W = (pv2Raw > 0) ? (pv2Raw * 0.1f) : (vpv2 * ipv2);

    uint32_t acRaw = ((uint32_t)r1[35] << 16) | r1[36];
    fac = r1[37] * 0.01f;
    vac = r1[38] * 0.1f;
    iac = r1[39] * 0.1f;
    uint32_t pacL1 = ((uint32_t)r1[40] << 16) | r1[41];
    if (acRaw > 0) acW = acRaw * 0.1f;
    else if (pacL1 > 0) acW = pacL1 * 0.1f;
    else acW = vac * iac;

    uint32_t dayRaw = ((uint32_t)r2[10] << 16) | r2[11];
    uint32_t totRaw = ((uint32_t)r2[12] << 16) | r2[13];
    eToday = dayRaw * 0.1f;
    eTotal = totRaw * 0.1f;

    delay(50);
    if (mbRead(MODBUS_SLAVE_ID, 0x04, 93, 2, rT)) tempC = rT[0] * 0.1f;

    updateDayAndMonth(eToday, eTotal);

    if (!prevGrwOk) {
      delay(80);
      if (applySavedToGrowatt()) {
        diagMsg = "Tu dong nap lai cau hinh da luu";
      }
    }
    prevGrwOk = true;
    return;
  }

  failStreak++;
  if (failStreak >= 3) {
    grwOk = false;
    prevGrwOk = false;
    rs485Serial.begin(9600);
    rs485Serial.listen();
  }
}

void handleStatus() {
  String staIp = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : "Dang ket noi...";
  String rssiStr = (WiFi.status() == WL_CONNECTED) ? (" (" + String(WiFi.RSSI()) + "dBm)") : "";
  time_t now = time(nullptr);
  struct tm* ti = (now >= 1700000000) ? localtime(&now) : nullptr;

  uint8_t curD = (ti != nullptr) ? ti->tm_mday : 1;
  uint8_t curM = (ti != nullptr) ? (ti->tm_mon + 1) : (store.savedMonth > 0 ? store.savedMonth : 1);
  uint16_t curY = (ti != nullptr) ? (ti->tm_year + 1900) : (store.savedYear > 0 ? store.savedYear : 2027);

  float showToday = grwOk ? eToday : ((curD >= 1 && curD <= 31 && store.savedMonth == curM) ? (store.dayKwh10[curD - 1] * 0.1f) : 0.0f);
  float eMonth = (curM >= 1 && curM <= 12 && store.savedYear == curY) ? (store.monthKwh10[curM - 1] * 0.1f) : 0.0f;
  float showTotal = (grwOk && eTotal > 0) ? eTotal : (store.lastTotal10 * 0.1f);

  String j = "{";
  j += "\"ok\":" + String(grwOk ? "true" : "false") + ",";
  j += "\"status\":" + String(grwStatus) + ",";
  j += "\"pvW\":" + String(pvW, 1) + ",";
  j += "\"pv1W\":" + String(pv1W, 1) + ",";
  j += "\"vpv1\":" + String(vpv1, 1) + ",";
  j += "\"ipv1\":" + String(ipv1, 1) + ",";
  j += "\"pv2W\":" + String(pv2W, 1) + ",";
  j += "\"vpv2\":" + String(vpv2, 1) + ",";
  j += "\"ipv2\":" + String(ipv2, 1) + ",";
  j += "\"acW\":" + String(acW, 1) + ",";
  j += "\"vac\":" + String(vac, 1) + ",";
  j += "\"iac\":" + String(iac, 1) + ",";
  j += "\"fac\":" + String(fac, 2) + ",";
  j += "\"tempC\":" + String(tempC, 1) + ",";
  j += "\"eToday\":" + String(showToday, 1) + ",";
  j += "\"eMonth\":" + String(eMonth, 1) + ",";
  j += "\"eTotal\":" + String(showTotal, 1) + ",";
  j += "\"curD\":" + String(curD) + ",";
  j += "\"curM\":" + String(curM) + ",";
  j += "\"curY\":" + String(curY) + ",";
  j += "\"full\":" + String(fullExport ? "true" : "false") + ",";
  j += "\"pct\":" + String(limitPct) + ",";
  j += "\"meter\":" + String(useMeter ? "true" : "false") + ",";
  j += "\"staIp\":\"" + staIp + rssiStr + "\",";
  j += "\"apIp\":\"" + WiFi.softAPIP().toString() + "\",";
  j += "\"msg\":\"" + diagMsg + "\",";
  j += "\"dHist\":[";
  for (int i = 0; i < 31; i++) {
    if (i > 0) j += ",";
    float vDay = store.dayKwh10[i] * 0.1f;
    if (curD == (i + 1) && showToday > vDay) vDay = showToday;
    j += String(vDay, 1);
  }
  j += "],\"mHist\":[";
  for (int m = 0; m < 12; m++) {
    if (m > 0) j += ",";
    j += String(store.monthKwh10[m] * 0.1f, 1);
  }
  j += "]}";
  server.send(200, "application/json", j);
}

void handleControl() {
  fullExport = server.hasArg("full") && server.arg("full") == "1";
  useMeter = server.hasArg("meter") && server.arg("meter") == "1";
  if (server.hasArg("pct")) limitPct = constrain(server.arg("pct").toInt(), 0, 100);

  store.full = fullExport ? 1 : 0;
  store.meter = useMeter ? 1 : 0;
  store.pct = (uint8_t)limitPct;
  commitStore(true);

  bool ok = applySavedToGrowatt();

  if (ok) {
    diagMsg = fullExport ? "Da bat Hoa Luoi 100%" : ("Da luu gioi han: " + String(limitPct) + "% (" + String(limitPct * 50) + "W)");
    server.send(200, "text/plain", "Da luu!\n" + diagMsg);
  } else {
    diagMsg = "Da luu Flash (cho bien tan online)";
    server.send(200, "text/plain", "Da luu vao bo nho!\n" + diagMsg);
  }
}

void handleUpdatePage() {
  String u;
  u.reserve(2200);
  u += F("<!DOCTYPE html><html lang='vi'><head><meta charset='UTF-8'><meta name='viewport' content='width=device-width,initial-scale=1'>");
  u += F("<title>Nap Firmware OTA</title><style>");
  u += F("body{margin:0;background:#0a0f1d;color:#f1f5f9;font-family:system-ui,-apple-system,sans-serif;padding:16px}");
  u += F(".card{background:#111827;border:1px solid #1e293b;border-radius:16px;padding:20px;max-width:440px;margin:20px auto}");
  u += F("h2{margin:0 0 8px;color:#38bdf8;font-size:20px}p{margin:0 0 18px;color:#94a3b8;font-size:14px;line-height:1.4}");
  u += F(".file-box{background:#0b1222;border:1px solid #1e293b;border-radius:10px;padding:10px;margin-bottom:16px}");
  u += F("input[type=file]{width:100%;color:#cbd5e1;font-size:14px}");
  u += F("button{width:100%;background:#10b981;color:#052e16;border:none;border-radius:10px;padding:13px;font-weight:800;font-size:16px;cursor:pointer}");
  u += F("button:disabled{opacity:.6}.bar{height:8px;background:#1e293b;border-radius:6px;overflow:hidden;margin-top:14px;display:none}");
  u += F(".fill{height:100%;width:0;background:#10b981;transition:width .2s}.st{margin-top:10px;font-size:13px;color:#facc15;text-align:center}");
  u += F("a{display:inline-block;margin-top:18px;color:#38bdf8;text-decoration:none;font-size:14px;font-weight:600}");
  u += F("</style></head><body><div class='card'><h2>Nap Firmware OTA (.bin)</h2>");
  u += F("<p>Chon file .bin roi bam Nap len ShineWiFi-X. Khong tat nguon khi dang nap.</p>");
  u += F("<div class='file-box'><input type='file' id='f' accept='.bin'></div>");
  u += F("<button id='btn' onclick='up()'>Nap .bin len ShineWiFi-X</button>");
  u += F("<div class='bar' id='bar'><div class='fill' id='fill'></div></div><div class='st' id='st'></div>");
  u += F("<a href='/'>&larr; Quay lai trang chinh</a></div><script>");
  u += F("function up(){let f=document.getElementById('f').files[0];if(!f){alert('Vui long chon file .bin');return;}");
  u += F("let btn=document.getElementById('btn'),st=document.getElementById('st'),bar=document.getElementById('bar'),fill=document.getElementById('fill');");
  u += F("btn.disabled=true;bar.style.display='block';st.innerText='Dang nap: 0%';");
  u += F("let fd=new FormData();fd.append('update',f);let x=new XMLHttpRequest();x.open('POST','/update',true);");
  u += F("x.upload.onprogress=e=>{if(e.lengthComputable){let p=Math.round(e.loaded*100/e.total);fill.style.width=p+'%';st.innerText='Dang nap: '+p+'%';}};");
  u += F("x.onload=()=>{if(x.status==200){st.style.color='#4ade80';let sec=7;let tm=setInterval(()=>{st.innerText='Nap thanh cong! Tu dong ve trang chinh sau '+sec+'s...';sec--;if(sec<0){clearInterval(tm);location.href='/';}},1000);}else{st.innerText='Loi nap OTA!';btn.disabled=false;}};");
  u += F("x.onerror=()=>{st.innerText='Mat ket noi khi nap!';btn.disabled=false;};x.send(fd);}");
  u += F("</script></body></html>");
  server.send(200, "text/html", u);
}

void handleRoot() {
  String h;
  h.reserve(10800);
  h += F("<!DOCTYPE html><html lang='vi'><head><meta charset='UTF-8'><meta name='viewport' content='width=device-width,initial-scale=1'>");
  h += F("<title>GROWATT MIN 5000TL-X LOCAL</title><style>");
  h += F("body{margin:0;background:#0a0f1d;color:#f1f5f9;font-family:system-ui,-apple-system,sans-serif;padding:12px}");
  h += F(".hdr{display:flex;justify-content:space-between;align-items:center;margin:2px 0 12px}");
  h += F(".hdr-t{color:#38bdf8;font-weight:800;font-size:15px;letter-spacing:.4px}");
  h += F(".btn-sen{background:#0284c7;color:#fff;padding:6px 12px;border-radius:10px;text-decoration:none;font-size:12px;font-weight:800;white-space:nowrap}");
  h += F(".card{background:#111827;border:1px solid #1e293b;border-radius:14px;padding:14px;margin-bottom:12px}");
  h += F(".ttl{font-size:12px;font-weight:700;color:#94a3b8;text-transform:uppercase;margin-bottom:10px;display:flex;justify-content:space-between}");
  h += F(".grid3{display:grid;grid-template-columns:repeat(3,1fr);gap:8px}");
  h += F(".box{background:#0b1222;border:1px solid #1e293b;border-radius:10px;padding:10px 6px;text-align:center}");
  h += F(".v-day{font-size:18px;font-weight:800;color:#10b981}.v-mon{font-size:18px;font-weight:800;color:#f59e0b}.v-tot{font-size:18px;font-weight:800;color:#60a5fa}");
  h += F(".sub{font-size:11px;color:#94a3b8;margin-top:4px}");
  h += F(".row{display:flex;justify-content:space-between;align-items:center;padding:5px 0;font-size:14px}");
  h += F(".chk-box{display:flex;align-items:flex-start;gap:10px;background:#0b1222;border:1px solid #1e293b;border-radius:10px;padding:10px;margin-bottom:10px;cursor:pointer}");
  h += F(".chk-box input{width:20px;height:20px;margin-top:2px;accent-color:#22c55e}");
  h += F(".ctrl-row{display:flex;align-items:center;gap:8px;margin-top:8px}");
  h += F("input[type=number]{width:72px;padding:8px;border-radius:8px;border:1px solid #334155;background:#0b1222;color:#fff;font-size:15px;font-weight:700;text-align:center}");
  h += F("button{background:#0284c7;color:#fff;border:none;border-radius:8px;padding:9px 16px;font-weight:700;font-size:14px;cursor:pointer}");
  h += F(".chart{display:flex;align-items:flex-end;gap:4px;height:115px;background:#0b1222;border:1px solid #1e293b;border-radius:10px;padding:10px 8px 6px;overflow-x:auto}");
  h += F(".bar-col{flex:1;min-width:10px;max-width:72px;margin:0 auto;display:flex;flex-direction:column;align-items:center;height:100%;justify-content:flex-end;cursor:pointer}");
  h += F(".bar-val{width:100%;background:linear-gradient(180deg,#38bdf8,#0284c7);border-radius:4px 4px 0 0;min-height:2px;transition:height .3s}");
  h += F(".bar-cur{background:linear-gradient(180deg,#4ade80,#16a34a)!important}");
  h += F(".d-lbl{font-size:10px;color:#94a3b8;margin-top:4px;font-weight:700}");
  h += F(".m-lbl{font-size:10px;color:#94a3b8;margin-top:4px;font-weight:700}");
  h += F("@keyframes dashRight{to{stroke-dashoffset:-24}}");
  h += F(".flow-r{stroke:#f97316;stroke-width:3.5;stroke-linecap:round;stroke-dasharray:6 6;animation:dashRight .65s linear infinite}");
  h += F("</style></head><body>");
  h += F("<div class='hdr'><span class='hdr-t'>GROWATT MIN 5000TL-X LOCAL</span><a href='http://192.168.1.2' class='btn-sen'>Web Sen 4K &nearr;</a></div>");
  h += F("<div class='card' style='padding:14px 8px;background:radial-gradient(circle at center,#17253b 0%,#0b1222 100%)'>");
  h += F("<svg viewBox='0 0 360 166' width='100%' style='display:block'>");
  h += F("<line x1='86' y1='76' x2='142' y2='76' stroke='#1e293b' stroke-width='4' stroke-linecap='round'/>");
  h += F("<line x1='218' y1='76' x2='276' y2='76' stroke='#1e293b' stroke-width='4' stroke-linecap='round'/>");
  h += F("<line id='lnPv' x1='86' y1='76' x2='142' y2='76' stroke='none'/>");
  h += F("<line id='lnGrid' x1='218' y1='76' x2='276' y2='76' stroke='none'/>");
  h += F("<circle cx='78' cy='24' r='7' fill='#fbbf24'/>");
  h += F("<path d='M78 11 L78 14 M78 34 L78 37 M65 24 L68 24 M88 24 L91 24 M69 15 L71 17 M85 31 L87 33 M87 15 L85 17 M71 31 L69 33' stroke='#fbbf24' stroke-width='1.5' stroke-linecap='round'/>");
  h += F("<path d='M33 84 L44 56 L70 56 L81 84 Z' fill='#0c4a6e' stroke='#38bdf8' stroke-width='1.8' stroke-linejoin='round'/>");
  h += F("<path d='M38 70 L76 70 M53 56 L49 84 M61 56 L65 84' stroke='#38bdf8' stroke-width='1.2'/>");
  h += F("<text id='svPv' x='57' y='108' fill='#38bdf8' font-size='14' font-weight='800' text-anchor='middle'>0 W</text>");
  h += F("<rect x='144' y='34' width='72' height='84' rx='12' fill='#0f172a' stroke='#ea580c' stroke-width='2.5'/>");
  h += F("<rect x='155' y='44' width='50' height='52' rx='8' fill='#f8fafc'/>");
  h += F("<text x='180' y='55' fill='#334155' font-size='7.2' font-weight='900' text-anchor='middle'>GROWATT</text>");
  h += F("<rect x='161' y='60' width='38' height='22' rx='4' fill='#0f172a'/>");
  h += F("<path d='M180 64 C185 68 185 74 180 78 C175 74 175 68 180 64 Z' fill='#22c55e'/>");
  h += F("<rect x='166' y='88' width='28' height='3' rx='1.5' fill='#cbd5e1'/>");
  h += F("<text x='180' y='109' fill='#fb923c' font-size='8.5' font-weight='800' text-anchor='middle'>MIN 5K</text>");
  h += F("<path d='M294 88 L302 50 L310 88 M288 60 L316 60 M291 70 L313 70 M297 60 L307 70 M307 60 L297 70' fill='none' stroke='#cbd5e1' stroke-width='1.8' stroke-linecap='round'/>");
  h += F("<text id='svAc' x='302' y='108' fill='#22c55e' font-size='14' font-weight='800' text-anchor='middle'>0 W</text>");
  h += F("<text id='svSt' x='180' y='152' fill='#38bdf8' font-size='11' font-weight='800' letter-spacing='.5' text-anchor='middle'>GROWATT MIN 5000TL-X</text>");
  h += F("</svg></div>");
  h += F("<div class='card'><div class='grid3'>");
  h += F("<div class='box'><div class='v-day' id='eDay'>0.0 kWh</div><div class='sub'>Hom Nay</div></div>");
  h += F("<div class='box'><div class='v-mon' id='eMon'>0.0 kWh</div><div class='sub'>Thang Nay</div></div>");
  h += F("<div class='box'><div class='v-tot' id='eTot'>0.0 kWh</div><div class='sub'>Tong San Luong</div></div>");
  h += F("</div></div>");
  h += F("<div class='card'><div class='ttl'>DAN PIN MAT TROI (PV1 & PV2)</div>");
  h += F("<div class='row'><span style='color:#94a3b8'>PV1:</span><b id='pv1'>-- V | -- A | -- W</b></div>");
  h += F("<div class='row'><span style='color:#94a3b8'>PV2:</span><b id='pv2'>-- V | -- A | -- W</b></div></div>");
  h += F("<div class='card'><div class='ttl'>LUOI DIEN AC & NHIET DO</div>");
  h += F("<div class='row'><span style='color:#94a3b8'>AC:</span><b id='acInfo'>-- V | -- A | -- Hz</b></div>");
  h += F("<div class='row'><span style='color:#94a3b8'>Nhiet Do / Trang Thai:</span><b id='stInfo'>-- C | Code: --</b></div></div>");
  h += F("<div class='card'><div class='ttl'><span id='moTtl'>NGAY</span><span id='selDay' style='color:#38bdf8'>Bam cot xem chi tiet</span></div>");
  h += F("<div class='chart' id='chartD'></div></div>");
  h += F("<div class='card'><div class='ttl'><span id='yrTtl'>THANG</span><span id='selMon' style='color:#f59e0b'>Bam cot xem chi tiet</span></div>");
  h += F("<div class='chart' id='chartM'></div></div>");
  h += F("<div class='card'><div class='ttl'>CHE DO HOA LUOI & BAM TAI</div>");
  h += F("<label class='chk-box'><input type='checkbox' id='chkFull' onchange='saveCtrl()'><div><b style='color:#4ade80'>Bat Hoa Luoi (Tat Bam Tai - Chay het PV)</b><div class='sub'>Bo tich = Gioi han cong suat phat theo % ben duoi</div></div></label>");
  h += F("<label class='chk-box'><input type='checkbox' id='chkMeter' checked onchange='saveCtrl()'><div><b style='color:#38bdf8'>Su dung Meter ngoai (Reg 122/123)</b><div class='sub'>Bo tich neu khong gan Meter (dung Reg 3, khong bao loi)</div></div></label>");
  h += F("<div class='ctrl-row'><span style='font-size:13px;color:#cbd5e1;flex:1'>CS phat / du hoa luoi:</span><input type='number' id='pctIn' min='0' max='100' value='10' oninput='updW()'><b>%</b><span id='wCalc' style='color:#f59e0b;font-size:12px;font-weight:700'>(500 W)</span><button onclick='saveCtrl()'>Luu</button></div>");
  h += F("<div id='msg' style='font-size:12px;color:#94a3b8;margin-top:8px'>San sang</div></div>");
  h += F("<div class='card'><div class='ttl'>THIET LAP WI-FI & THONG SO</div>");
  h += F("<div class='row'><span style='color:#94a3b8'>AP: Growatt-Shine</span><b id='apIp' style='color:#38bdf8'>192.168.4.1</b></div>");
  h += F("<div class='row'><span style='color:#94a3b8'>Wi-Fi nha: TUAN BIEN</span><b id='staIp' style='color:#4ade80'>192.168.1.15</b></div></div>");
  h += F("<div style='text-align:center;margin:8px 0;display:flex;justify-content:center;gap:10px'><a href='http://192.168.1.2' style='display:inline-block;background:#0284c7;color:#fff;padding:10px 18px;border-radius:10px;text-decoration:none;font-size:13px;font-weight:700'>Chuyen Web Sen 4K &nearr;</a><a href='/update' style='display:inline-block;background:#1e293b;color:#38bdf8;padding:10px 18px;border-radius:10px;text-decoration:none;font-size:13px;font-weight:700'>Nap Firmware OTA (.bin)</a></div>");
  h += F("<script>let initDone=false;");
  h += F("function updW(){let p=Math.max(0,Math.min(100,parseInt(document.getElementById('pctIn').value||0)));document.getElementById('wCalc').innerText='('+(p*50)+' W)';}");
  h += F("function renderDChart(arr,curD,curM,curY){if(!arr)return;");
  h += F("let y=(curY>2020)?curY:new Date().getFullYear(),m=(curM>0)?curM:(new Date().getMonth()+1);");
  h += F("let maxMDay=new Date(y,m,0).getDate();");
  h += F("let showD=(curD>0)?Math.min(curD,maxMDay):1;");
  h += F("let sub=arr.slice(0,showD);let mx=Math.max(1,...sub);let html='';");
  h += F("sub.forEach((v,i)=>{let d=i+1;let pct=Math.round(v*100/mx);let cls=(d==curD)?'bar-val bar-cur':'bar-val';");
  h += F("let lbl=(showD<=15||d==1||d%5==0||d==showD)?d:'';");
  h += F("html+=`<div class='bar-col' onclick=\"document.getElementById('selDay').innerText='Ngay ${d}/${m}: ${v.toFixed(1)} kWh'\"><div class='${cls}' style='height:${pct}%'></div><div class='d-lbl'>${lbl}</div></div>`;});");
  h += F("document.getElementById('chartD').innerHTML=html;}");
  h += F("function renderMChart(arr,curM,curY){if(!arr)return;");
  h += F("let showM=(curM>=1&&curM<=12)?curM:1;");
  h += F("let sub=arr.slice(0,showM);let mx=Math.max(1,...sub);let html='';");
  h += F("sub.forEach((v,i)=>{let m=i+1;let pct=Math.round(v*100/mx);let cls=(m==curM)?'bar-val bar-cur':'bar-val';");
  h += F("html+=`<div class='bar-col' onclick=\"document.getElementById('selMon').innerText='Thang ${m}/${curY}: ${v.toFixed(1)} kWh'\"><div class='${cls}' style='height:${pct}%'></div><div class='m-lbl'>T${m}</div></div>`;});");
  h += F("document.getElementById('chartM').innerHTML=html;}");
  h += F("function upd(){fetch('/api/status').then(r=>r.json()).then(d=>{");
  h += F("let pv=Math.round(d.pvW),ac=Math.round(d.acW);");
  h += F("document.getElementById('svPv').textContent=pv+' W';");
  h += F("document.getElementById('svAc').textContent=ac+' W';");
  h += F("document.getElementById('eDay').innerText=d.eToday.toFixed(1)+' kWh';");
  h += F("document.getElementById('eMon').innerText=(d.eMonth||0).toFixed(1)+' kWh';");
  h += F("document.getElementById('eTot').innerText=d.eTotal.toFixed(1)+' kWh';");
  h += F("if(d.curM>0&&d.curY>2020){document.getElementById('moTtl').innerText='NGAY ('+d.curY+'-'+(d.curM<10?'0'+d.curM:d.curM)+')';document.getElementById('yrTtl').innerText='THANG ('+d.curY+')';}");
  h += F("document.getElementById('svSt').textContent=d.ok?'GROWATT MIN 5000TL-X':'MAT KET NOI RS485';");
  h += F("document.getElementById('lnPv').setAttribute('class',pv>10?'flow-r':'');");
  h += F("document.getElementById('lnGrid').setAttribute('class',ac>10?'flow-r':'');");
  h += F("document.getElementById('pv1').innerText=d.vpv1.toFixed(1)+' V | '+d.ipv1.toFixed(1)+' A | '+Math.round(d.pv1W)+' W';");
  h += F("document.getElementById('pv2').innerText=d.vpv2.toFixed(1)+' V | '+d.ipv2.toFixed(1)+' A | '+Math.round(d.pv2W)+' W';");
  h += F("document.getElementById('acInfo').innerText=d.vac.toFixed(1)+' V | '+d.iac.toFixed(1)+' A | '+d.fac.toFixed(2)+' Hz';");
  h += F("document.getElementById('stInfo').innerText=d.tempC.toFixed(1)+' C | Code: '+d.status+(d.ok?'':' (Mat ket noi)');");
  h += F("document.getElementById('staIp').innerText=d.staIp;document.getElementById('apIp').innerText=d.apIp;");
  h += F("document.getElementById('msg').innerText=d.msg;renderDChart(d.dHist,d.curD,d.curM,d.curY);renderMChart(d.mHist,d.curM,d.curY);");
  h += F("if(!initDone){document.getElementById('chkFull').checked=d.full;document.getElementById('chkMeter').checked=d.meter;document.getElementById('pctIn').value=d.pct;updW();initDone=true;}");
  h += F("});}");
  h += F("function saveCtrl(){let f=document.getElementById('chkFull').checked?1:0;let m=document.getElementById('chkMeter').checked?1:0;let p=document.getElementById('pctIn').value;updW();fetch('/api/ctrl?full='+f+'&meter='+m+'&pct='+p).then(r=>r.text()).then(t=>{document.getElementById('msg').innerText=t.replace('\\n',' - ');alert(t);});}");
  h += F("setInterval(upd,2000);upd();</script></body></html>");
  server.send(200, "text/html", h);
}

void setup() {
  pinMode(LED_RED, OUTPUT);
  digitalWrite(LED_RED, LOW);
  if (RS485_DE_RE_PIN >= 0) {
    pinMode(RS485_DE_RE_PIN, OUTPUT);
    digitalWrite(RS485_DE_RE_PIN, LOW);
  }

  initStore();
  rs485Serial.begin(9600);
  rs485Serial.listen();
  delay(200);

  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID, AP_PASS);
  WiFi.hostname("growatt");
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  WiFi.config(local_IP, gateway, subnet, primaryDNS, secondaryDNS);

  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
    delay(250);
  }

  configTime(7 * 3600, 0, "pool.ntp.org", "google.com", "time.nist.gov");

  if (WiFi.status() == WL_CONNECTED) {
    digitalWrite(LED_RED, HIGH);
  }

  server.on("/", handleRoot);
  server.on("/api/status", handleStatus);
  server.on("/api/ctrl", handleControl);
  server.on("/update", HTTP_GET, handleUpdatePage);
  server.on("/update", HTTP_POST, []() {
    server.sendHeader("Connection", "close");
    server.send(Update.hasError() ? 500 : 200, "text/plain", Update.hasError() ? "FAIL" : "OK");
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
  });
  server.enableCORS(true);
  server.begin();
}

void loop() {
  server.handleClient();
  if (millis() - lastPoll >= 3000) {
    lastPoll = millis();
    pollGrowatt();
  }
  if (needSaveHist && millis() - lastPoll >= 600) {
    needSaveHist = false;
    commitStore(true);
  }
}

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
IPAddress dns1(8, 8, 8, 8);
IPAddress dns2(1, 1, 1, 1);

SoftwareSerial rs485Serial(2, 0);
ESP8266WebServer server(80);

#define LED_RED 16

unsigned long lastPoll = 0;
unsigned long lastSaveHist = 0;

bool grwOk = false, prevGrwOk = false;
uint16_t grwStatus = 0;
float pvW = 0, pv1W = 0, vpv1 = 0, ipv1 = 0, pv2W = 0, vpv2 = 0, ipv2 = 0;
float acW = 0, vac = 0, iac = 0, fac = 0, tempC = 0, eToday = 0, eTotal = 0;
bool fullExport = false, useMeter = true;
int limitPct = 10;
String diagMsg = "San sang";

struct DayRec {
  uint8_t day;
  uint8_t month;
  uint16_t kwh10;
};

struct SavedData {
  uint8_t magic;
  uint8_t full;
  uint8_t meter;
  uint8_t pct;
  DayRec hist[30];
};

SavedData store;

void commitStore() {
  EEPROM.put(0, store);
  EEPROM.commit();
}

void initStore() {
  EEPROM.begin(512);
  EEPROM.get(0, store);
  if (store.magic != 0xA6 || store.pct > 100) {
    memset(&store, 0, sizeof(store));
    store.magic = 0xA6;
    store.full = 0;
    store.meter = 1;
    store.pct = 10;
    commitStore();
  }
  fullExport = (store.full == 1);
  useMeter = (store.meter == 1);
  limitPct = store.pct;
}

void updateHistory30Days(float todayVal) {
  if (!grwOk || todayVal < 0) return;
  uint16_t val10 = (uint16_t)round(todayVal * 10.0f);

  time_t now = time(nullptr);
  uint8_t d = 0, m = 0;
  if (now >= 1700000000) {
    struct tm* ti = localtime(&now);
    d = ti->tm_mday;
    m = ti->tm_mon + 1;
  }

  bool changed = false;
  if (store.hist[29].day == 0 && d > 0) {
    store.hist[29].day = d;
    store.hist[29].month = m;
    changed = true;
  }

  if (d > 0 && store.hist[29].day > 0 && (store.hist[29].day != d || store.hist[29].month != m)) {
    for (int i = 0; i < 29; i++) {
      store.hist[i] = store.hist[i + 1];
    }
    uint16_t initToday = (val10 < store.hist[28].kwh10) ? val10 : 0;
    store.hist[29] = {d, m, initToday};
    changed = true;
  } else {
    if (val10 > store.hist[29].kwh10) {
      store.hist[29].kwh10 = val10;
      changed = true;
    }
  }

  if (changed && (millis() - lastSaveHist >= 600000UL || lastSaveHist == 0)) {
    lastSaveHist = millis();
    commitStore();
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

bool mbRead(uint8_t id, uint8_t func, uint16_t startReg, uint16_t count, uint16_t* outRegs) {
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

  rs485Serial.write(req, 8);
  rs485Serial.flush();

  uint8_t rx[260];
  size_t idx = 0;
  size_t expected = 5 + count * 2;
  unsigned long t0 = millis();
  while (millis() - t0 < 450) {
    while (rs485Serial.available() && idx < sizeof(rx)) {
      rx[idx++] = rs485Serial.read();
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
  return true;
}

bool mbWriteSingle(uint8_t id, uint16_t reg, uint16_t val) {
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

  rs485Serial.write(req, 8);
  rs485Serial.flush();

  uint8_t rx[16];
  size_t idx = 0;
  unsigned long t0 = millis();
  while (millis() - t0 < 450) {
    while (rs485Serial.available() && idx < sizeof(rx)) {
      rx[idx++] = rs485Serial.read();
    }
    if (idx >= 8) break;
    delay(2);
  }
  if (idx < 8) return false;
  uint16_t rCrc = rx[6] | (rx[7] << 8);
  return (rCrc == modbusCRC(rx, 6) && rx[0] == id && rx[1] == 0x06);
}

bool applySavedToGrowatt() {
  bool ok = true;
  if (useMeter) {
    ok &= mbWriteSingle(1, 122, fullExport ? 0 : 1);
    delay(50);
    ok &= mbWriteSingle(1, 123, fullExport ? 1000 : (uint16_t)(limitPct * 10));
    delay(50);
    ok &= mbWriteSingle(1, 3, 100);
  } else {
    mbWriteSingle(1, 122, 0);
    delay(50);
    ok &= mbWriteSingle(1, 3, fullExport ? 100 : (uint16_t)limitPct);
  }
  return ok;
}

void pollGrowatt() {
  uint16_t r[65];
  if (mbRead(1, 0x04, 0, 60, r)) {
    grwOk = true;
    grwStatus = r[0];

    uint32_t pvRaw = ((uint32_t)r[1] << 16) | r[2];
    pvW = pvRaw * 0.1f;
    vpv1 = r[3] * 0.1f;
    ipv1 = r[4] * 0.1f;
    uint32_t pv1Raw = ((uint32_t)r[5] << 16) | r[6];
    pv1W = (pv1Raw > 0) ? (pv1Raw * 0.1f) : (vpv1 * ipv1);

    vpv2 = r[7] * 0.1f;
    ipv2 = r[8] * 0.1f;
    uint32_t pv2Raw = ((uint32_t)r[9] << 16) | r[10];
    pv2W = (pv2Raw > 0) ? (pv2Raw * 0.1f) : (vpv2 * ipv2);

    uint32_t acRaw = ((uint32_t)r[35] << 16) | r[36];
    fac = r[37] * 0.01f;
    vac = r[38] * 0.1f;
    iac = r[39] * 0.1f;
    uint32_t pacL1 = ((uint32_t)r[40] << 16) | r[41];
    if (acRaw > 0) acW = acRaw * 0.1f;
    else if (pacL1 > 0) acW = pacL1 * 0.1f;
    else acW = vac * iac;

    uint32_t dayRaw = ((uint32_t)r[53] << 16) | r[54];
    uint32_t totRaw = ((uint32_t)r[55] << 16) | r[56];
    eToday = dayRaw * 0.1f;
    eTotal = totRaw * 0.1f;

    delay(40);
    if (mbRead(1, 0x04, 93, 2, r)) tempC = r[0] * 0.1f;

    updateHistory30Days(eToday);

    if (!prevGrwOk) {
      delay(50);
      if (applySavedToGrowatt()) {
        diagMsg = "Tu dong nap lai cau hinh da luu";
      }
    }
    prevGrwOk = true;
    return;
  }
  grwOk = false;
  prevGrwOk = false;
}

void handleStatus() {
  String staIp = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : "Dang ket noi...";
  String rssiStr = (WiFi.status() == WL_CONNECTED) ? (" (" + String(WiFi.RSSI()) + "dBm)") : "";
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
  j += "\"eToday\":" + String(eToday, 1) + ",";
  j += "\"eTotal\":" + String(eTotal, 1) + ",";
  j += "\"full\":" + String(fullExport ? "true" : "false") + ",";
  j += "\"pct\":" + String(limitPct) + ",";
  j += "\"meter\":" + String(useMeter ? "true" : "false") + ",";
  j += "\"staIp\":\"" + staIp + rssiStr + "\",";
  j += "\"apIp\":\"" + WiFi.softAPIP().toString() + "\",";
  j += "\"msg\":\"" + diagMsg + "\",";
  j += "\"hist\":[";
  for (int i = 0; i < 30; i++) {
    if (i > 0) j += ",";
    char dt[12];
    if (store.hist[i].day > 0) snprintf(dt, sizeof(dt), "%02d/%02d", store.hist[i].day, store.hist[i].month);
    else strcpy(dt, "--/--");
    j += "{\"d\":\"" + String(dt) + "\",\"v\":" + String(store.hist[i].kwh10 * 0.1f, 1) + "}";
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
  commitStore();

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
  h.reserve(8600);
  h += F("<!DOCTYPE html><html lang='vi'><head><meta charset='UTF-8'><meta name='viewport' content='width=device-width,initial-scale=1'>");
  h += F("<title>GROWATT MIN 5000TL-X LOCAL</title><style>");
  h += F("body{margin:0;background:#0a0f1d;color:#f1f5f9;font-family:system-ui,-apple-system,sans-serif;padding:12px}");
  h += F(".hdr{text-align:center;color:#38bdf8;font-weight:800;font-size:16px;letter-spacing:.5px;margin:4px 0 12px}");
  h += F(".card{background:#111827;border:1px solid #1e293b;border-radius:14px;padding:14px;margin-bottom:12px}");
  h += F(".ttl{font-size:12px;font-weight:700;color:#94a3b8;text-transform:uppercase;margin-bottom:10px;display:flex;justify-content:space-between}");
  h += F(".grid{display:grid;grid-template-columns:1fr 1fr;gap:10px}");
  h += F(".box{background:#0b1222;border:1px solid #1e293b;border-radius:10px;padding:12px;text-align:center}");
  h += F(".v-pv{font-size:24px;font-weight:800;color:#f59e0b}.v-ac{font-size:24px;font-weight:800;color:#22c55e}");
  h += F(".v-day{font-size:22px;font-weight:800;color:#10b981}.v-tot{font-size:22px;font-weight:800;color:#60a5fa}");
  h += F(".sub{font-size:12px;color:#94a3b8;margin-top:4px}");
  h += F(".flow3d{background:#0b1222;border:1px solid #1e293b;border-radius:12px;padding:10px 8px;margin-bottom:12px}");
  h += F(".flow-svg{width:100%;max-width:440px;height:auto;display:block;margin:0 auto;overflow:visible}");
  h += F(".f-base{fill:none;stroke-linecap:round;stroke-linejoin:round;opacity:.25}");
  h += F(".f-stream{fill:none;stroke-linecap:round;stroke-linejoin:round;stroke-dasharray:9 8;animation:fMove 1.1s linear infinite;opacity:0}");
  h += F(".f-stream.rev{animation-direction:reverse}.f-stream.on{opacity:.96}");
  h += F("@keyframes fMove{to{stroke-dashoffset:-34}}");
  h += F(".flow-meta{display:flex;justify-content:space-between;font-size:11px;color:#94a3b8;margin-top:6px;padding:0 4px}");
  h += F(".flow-meta b{color:#e2e8f0}");
  h += F(".row{display:flex;justify-content:space-between;align-items:center;padding:5px 0;font-size:14px}");
  h += F(".chk-box{display:flex;align-items:flex-start;gap:10px;background:#0b1222;border:1px solid #1e293b;border-radius:10px;padding:10px;margin-bottom:10px;cursor:pointer}");
  h += F(".chk-box input{width:20px;height:20px;margin-top:2px;accent-color:#22c55e}");
  h += F(".ctrl-row{display:flex;align-items:center;gap:8px;margin-top:8px}");
  h += F("input[type=number]{width:72px;padding:8px;border-radius:8px;border:1px solid #334155;background:#0b1222;color:#fff;font-size:15px;font-weight:700;text-align:center}");
  h += F("button{background:#0284c7;color:#fff;border:none;border-radius:8px;padding:9px 16px;font-weight:700;font-size:14px;cursor:pointer}");
  h += F(".chart{display:flex;align-items:flex-end;gap:3px;height:110px;background:#0b1222;border:1px solid #1e293b;border-radius:10px;padding:10px 6px 6px;overflow-x:auto}");
  h += F(".bar-col{flex:1;min-width:14px;display:flex;flex-direction:column;align-items:center;height:100%;justify-content:flex-end;cursor:pointer}");
  h += F(".bar-val{width:100%;background:linear-gradient(180deg,#38bdf8,#0284c7);border-radius:3px 3px 0 0;min-height:2px;transition:height .3s}");
  h += F(".bar-col:last-child .bar-val{background:linear-gradient(180deg,#4ade80,#16a34a)}");
  h += F(".bar-lbl{font-size:9px;color:#64748b;margin-top:4px;writing-mode:vertical-rl;transform:rotate(180deg);height:26px}");
  h += F("</style></head><body>");
  h += F("<div class='hdr'>GROWATT MIN 5000TL-X LOCAL</div>");
  h += F("<div class='card'>");
  h += F("<div class='flow3d'><svg class='flow-svg' viewBox='0 0 420 265' xmlns='http://www.w3.org/2000/svg'>");
  // Mat san 3D tach biet ro voi dan PV tren cao
  h += F("<polygon points='210,250 34,196 210,144 386,196' fill='#0d182b' stroke='#1e345c' stroke-width='1.8'/>");
  // Cot nang + dan PV tren cao (tang 1, cach xa bien tan)
  h += F("<line x1='210' y1='116' x2='210' y2='148' stroke='#475569' stroke-width='4' stroke-linecap='round'/>");
  h += F("<line x1='190' y1='148' x2='230' y2='148' stroke='#64748b' stroke-width='3' stroke-linecap='round'/>");
  h += F("<polygon points='136,54 210,14 284,54 210,96' fill='#0f294a' stroke='#38bdf8' stroke-width='2.4'/>");
  h += F("<polygon points='151,53 210,21 269,53 210,86' fill='#1d4ed8' stroke='#93c5fd' stroke-width='1.6'/>");
  h += F("<line x1='171' y1='42' x2='229' y2='75' stroke='#bfdbfe' stroke-width='1.2'/>");
  h += F("<line x1='190' y1='32' x2='248' y2='65' stroke='#bfdbfe' stroke-width='1.2'/>");
  h += F("<line x1='210' y1='21' x2='180' y2='69' stroke='#bfdbfe' stroke-width='1.2'/>");
  h += F("<line x1='240' y1='37' x2='210' y2='86' stroke='#bfdbfe' stroke-width='1.2'/>");
  // Tru dien cao the (trai)
  h += F("<line x1='66' y1='200' x2='66' y2='96' stroke='#64748b' stroke-width='4' stroke-linecap='round'/>");
  h += F("<line x1='45' y1='116' x2='87' y2='116' stroke='#94a3b8' stroke-width='2.8' stroke-linecap='round'/>");
  h += F("<line x1='50' y1='135' x2='82' y2='135' stroke='#94a3b8' stroke-width='2.8' stroke-linecap='round'/>");
  h += F("<line x1='54' y1='154' x2='78' y2='154' stroke='#64748b' stroke-width='2.2' stroke-linecap='round'/>");
  h += F("<line x1='66' y1='96' x2='45' y2='116' stroke='#64748b' stroke-width='1.6'/>");
  h += F("<line x1='66' y1='96' x2='87' y2='116' stroke='#64748b' stroke-width='1.6'/>");
  // Bien tan Growatt 3D (giua)
  h += F("<polygon points='172,204 210,224 210,168 172,148' fill='#142744' stroke='#38bdf8' stroke-width='2'/>");
  h += F("<polygon points='210,224 248,204 248,148 210,168' fill='#1b355c' stroke='#60a5fa' stroke-width='2'/>");
  h += F("<polygon points='172,148 210,128 248,148 210,168' fill='#254b82' stroke='#93c5fd' stroke-width='1.6'/>");
  h += F("<rect x='194' y='174' width='32' height='14' rx='3' fill='#0b1222' stroke='#38bdf8' stroke-width='1.2'/>");
  // Ngoi nha 3D (phai)
  h += F("<polygon points='312,202 352,222 352,172 312,152' fill='#162642' stroke='#3b5c94' stroke-width='1.8'/>");
  h += F("<polygon points='352,222 388,204 388,154 352,172' fill='#1e345c' stroke='#60a5fa' stroke-width='1.8'/>");
  h += F("<polygon points='304,156 350,128 396,154 352,178' fill='#0f294a' stroke='#f59e0b' stroke-width='2.2'/>");
  h += F("<polygon points='324,188 338,195 338,213 324,206' fill='#fbbf24' opacity='.9'/>");
  // Luong chay PV doc tu tren cao xuong bien tan
  h += F("<path class='f-base' d='M210,96 L210,136' stroke='#f59e0b' stroke-width='4.5'/>");
  h += F("<path id='flowPv' class='f-stream' d='M210,96 L210,136' stroke='#fbbf24' stroke-width='4.5'/>");
  // Luong chay Luoi <-> Bien tan
  h += F("<path class='f-base' d='M87,148 L172,176' stroke='#38bdf8' stroke-width='4.5'/>");
  h += F("<path id='flowGrid' class='f-stream' d='M87,148 L172,176' stroke='#38bdf8' stroke-width='4.5'/>");
  // Luong chay Bien tan -> Nha
  h += F("<path class='f-base' d='M248,176 L312,176' stroke='#22c55e' stroke-width='4.5'/>");
  h += F("<path id='flowLoad' class='f-stream' d='M248,176 L312,176' stroke='#4ade80' stroke-width='4.5'/>");
  h += F("</svg>");
  h += F("<div class='flow-meta'><span>Luoi: <b id='flGrid'>0 W</b></span><span>PV: <b id='flPv'>0 W</b></span><span>AC: <b id='flLoad'>0 W</b></span></div></div>");
  h += F("<div class='grid'>");
  h += F("<div class='box'><div class='v-pv' id='pvW'>0 W</div><div class='sub'>PV</div></div>");
  h += F("<div class='box'><div class='v-ac' id='acW'>0 W</div><div class='sub'>AC</div></div>");
  h += F("<div class='box'><div class='v-day' id='eDay'>0.0 kWh</div><div class='sub'>San Luong Hom Nay</div></div>");
  h += F("<div class='box'><div class='v-tot' id='eTot'>0.0 kWh</div><div class='sub'>Tong San Luong</div></div>");
  h += F("</div></div>");
  h += F("<div class='card'><div class='ttl'><span>SAN LUONG 30 NGAY</span><span id='selDay' style='color:#38bdf8'>Bam cot xem chi tiet</span></div>");
  h += F("<div class='chart' id='chart30'></div></div>");
  h += F("<div class='card'><div class='ttl'>DAN PIN MAT TROI (PV1 & PV2)</div>");
  h += F("<div class='row'><span style='color:#94a3b8'>PV1:</span><b id='pv1'>-- V | -- A | -- W</b></div>");
  h += F("<div class='row'><span style='color:#94a3b8'>PV2:</span><b id='pv2'>-- V | -- A | -- W</b></div></div>");
  h += F("<div class='card'><div class='ttl'>LUOI DIEN AC & NHIET DO</div>");
  h += F("<div class='row'><span style='color:#94a3b8'>AC:</span><b id='acInfo'>-- V | -- A | -- Hz</b></div>");
  h += F("<div class='row'><span style='color:#94a3b8'>Nhiet Do / Trang Thai:</span><b id='stInfo'>-- C | Code: --</b></div></div>");
  h += F("<div class='card'><div class='ttl'>CHE DO HOA LUOI & BAM TAI</div>");
  h += F("<label class='chk-box'><input type='checkbox' id='chkFull' onchange='saveCtrl()'><div><b style='color:#4ade80'>Bat Hoa Luoi (Tat Bam Tai - Chay het PV)</b><div class='sub'>Bo tich = Gioi han cong suat phat theo % ben duoi</div></div></label>");
  h += F("<label class='chk-box'><input type='checkbox' id='chkMeter' checked onchange='saveCtrl()'><div><b style='color:#38bdf8'>Su dung Meter ngoai (Reg 122/123)</b><div class='sub'>Bo tich neu khong gan Meter (dung Reg 3, khong bao loi)</div></div></label>");
  h += F("<div class='ctrl-row'><span style='font-size:13px;color:#cbd5e1;flex:1'>CS phat / du hoa luoi:</span><input type='number' id='pctIn' min='0' max='100' value='10' oninput='updW()'><b>%</b><span id='wCalc' style='color:#f59e0b;font-size:12px;font-weight:700'>(500 W)</span><button onclick='saveCtrl()'>Luu</button></div>");
  h += F("<div id='msg' style='font-size:12px;color:#94a3b8;margin-top:8px'>San sang</div></div>");
  h += F("<div class='card'><div class='ttl'>THIET LAP WI-FI & THONG SO</div>");
  h += F("<div class='row'><span style='color:#94a3b8'>AP: Growatt-Shine-Phu</span><b id='apIp' style='color:#38bdf8'>192.168.4.1</b></div>");
  h += F("<div class='row'><span style='color:#94a3b8'>Wi-Fi nha: TUAN BIEN</span><b id='staIp' style='color:#4ade80'>192.168.1.15</b></div></div>");
  h += F("<div style='text-align:center;margin:8px 0'><a href='/update' style='display:inline-block;background:#1e293b;color:#38bdf8;padding:10px 18px;border-radius:10px;text-decoration:none;font-size:13px;font-weight:700'>Nap Firmware OTA (.bin)</a></div>");
  h += F("<script>let initDone=false;");
  h += F("function updW(){let p=Math.max(0,Math.min(100,parseInt(document.getElementById('pctIn').value||0)));document.getElementById('wCalc').innerText='('+(p*50)+' W)';}");
  h += F("function updFlow(d){let pv=Math.max(0,d.pvW||0),ac=Math.max(0,d.acW||0);");
  h += F("let hasGrid=(typeof d.gridW==='number'&&isFinite(d.gridW));let gw=hasGrid?d.gridW:0;");
  h += F("let fPv=document.getElementById('flowPv'),fGr=document.getElementById('flowGrid'),fLd=document.getElementById('flowLoad');");
  h += F("fPv.className.baseVal='f-stream'+(pv>5?' on':'');");
  h += F("fGr.className.baseVal='f-stream'+(hasGrid&&Math.abs(gw)>5?(gw>5?' on rev':' on'):'');");
  h += F("fLd.className.baseVal='f-stream'+(ac>5?' on':'');");
  h += F("document.getElementById('flPv').innerText=Math.round(pv)+' W';");
  h += F("document.getElementById('flGrid').innerText=hasGrid?((gw>5?'Xuat ':'')+(gw<-5?'Mua ':'')+Math.round(Math.abs(gw))+' W'):'0 W';");
  h += F("document.getElementById('flLoad').innerText=Math.round(ac)+' W';}");
  h += F("function renderChart(arr){if(!arr)return;let mx=Math.max(1,...arr.map(x=>x.v));let html='';");
  h += F("arr.forEach(x=>{let pct=Math.round(x.v*100/mx);html+=`<div class='bar-col' onclick=\"document.getElementById('selDay').innerText='Ngay ${x.d}: ${x.v.toFixed(1)} kWh'\"><div class='bar-val' style='height:${pct}%'></div><div class='bar-lbl'>${x.d}</div></div>`;});");
  h += F("document.getElementById('chart30').innerHTML=html;}");
  h += F("function upd(){fetch('/api/status').then(r=>r.json()).then(d=>{");
  h += F("document.getElementById('pvW').innerText=Math.round(d.pvW)+' W';");
  h += F("document.getElementById('acW').innerText=Math.round(d.acW)+' W';");
  h += F("document.getElementById('eDay').innerText=d.eToday.toFixed(1)+' kWh';");
  h += F("document.getElementById('eTot').innerText=d.eTotal.toFixed(1)+' kWh';");
  h += F("document.getElementById('pv1').innerText=d.vpv1.toFixed(1)+' V | '+d.ipv1.toFixed(1)+' A | '+Math.round(d.pv1W)+' W';");
  h += F("document.getElementById('pv2').innerText=d.vpv2.toFixed(1)+' V | '+d.ipv2.toFixed(1)+' A | '+Math.round(d.pv2W)+' W';");
  h += F("document.getElementById('acInfo').innerText=d.vac.toFixed(1)+' V | '+d.iac.toFixed(1)+' A | '+d.fac.toFixed(2)+' Hz';");
  h += F("document.getElementById('stInfo').innerText=d.tempC.toFixed(1)+' C | Code: '+d.status+(d.ok?'':' (Mat ket noi)');");
  h += F("document.getElementById('staIp').innerText=d.staIp;document.getElementById('apIp').innerText=d.apIp;");
  h += F("document.getElementById('msg').innerText=d.msg;updFlow(d);renderChart(d.hist);");
  h += F("if(!initDone){document.getElementById('chkFull').checked=d.full;document.getElementById('chkMeter').checked=d.meter;document.getElementById('pctIn').value=d.pct;updW();initDone=true;}");
  h += F("});}");
  h += F("function saveCtrl(){let f=document.getElementById('chkFull').checked?1:0;let m=document.getElementById('chkMeter').checked?1:0;let p=document.getElementById('pctIn').value;updW();fetch('/api/ctrl?full='+f+'&meter='+m+'&pct='+p).then(r=>r.text()).then(t=>{document.getElementById('msg').innerText=t.replace('\\n',' - ');alert(t);});}");
  h += F("setInterval(upd,2000);upd();</script></body></html>");
  server.send(200, "text/html", h);
}

void setup() {
  pinMode(LED_RED, OUTPUT);
  digitalWrite(LED_RED, LOW);

  initStore();
  rs485Serial.begin(9600);
  delay(200);

  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID, AP_PASS);
  WiFi.config(local_IP, gateway, subnet, dns1, dns2);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  configTime(7 * 3600, 0, "pool.ntp.org", "google.com", "time.nist.gov");

  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
    delay(250);
  }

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
  if (millis() - lastPoll >= 2000) {
    lastPoll = millis();
    pollGrowatt();
  }
}

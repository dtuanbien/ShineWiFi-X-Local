#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPUpdateServer.h>

ESP8266WebServer server(80);
ESP8266HTTPUpdateServer httpUpdater;

void setup() {
  pinMode(2, OUTPUT); // Đèn LED xanh dương tích hợp trên chip ESP8266
  
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP("Growatt_Setup"); // Phát WiFi không mật khẩu
  WiFi.begin("TUAN BIEN", "76767676");

  httpUpdater.setup(&server);
  server.on("/", []() {
    server.send(200, "text/plain", "Mach ShineWiFi-X da song! IP: " + WiFi.localIP().toString());
  });
  server.begin();
}

void loop() {
  server.handleClient();
  // Nháy đèn xanh mỗi 0.5 giây để báo hiệu chip đang chạy bình thường
  digitalWrite(2, (millis() / 500) % 2);
}

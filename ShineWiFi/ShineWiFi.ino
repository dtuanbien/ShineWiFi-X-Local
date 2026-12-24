esphome:
  name: growatt-shine-phu
  friendly_name: "Growatt Shine Phu"

esp8266:
  board: esp01_1m

wifi:
  ssid: "TUAN BIEN"
  password: "MẬT_KHẨU_WIFI_CỦA_BẠN"
  manual_ip:
    static_ip: 192.168.1.50
    gateway: 192.168.1.1
    subnet: 255.255.255.0

logger:
  baud_rate: 0

api:
ota:
  platform: esphome

web_server:
  port: 80

uart:
  id: mod_bus
  tx_pin: GPIO0    # Chân IO0 trên ShineWiFi-X -> nối RXD của mạch RS485 xanh
  rx_pin: GPIO2    # Chân LED xanh dương (GPIO2) -> nối TXD của mạch RS485 xanh
  baud_rate: 9600
  stop_bits: 1

modbus:
  id: growatt_modbus
  uart_id: mod_bus

modbus_controller:
  - id: growatt
    address: 0x1
    modbus_id: growatt_modbus
    update_interval: 2s

sensor:
  # 1. Công suất giàn pin PV (W)
  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "Growatt PV Power"
    id: growatt_pv_power
    register_type: read
    address: 1
    unit_of_measurement: "W"
    value_type: U_DWORD
    filters:
      - multiply: 0.1

  # 2. Công suất phát ra lưới AC (W)
  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "Growatt AC Power"
    id: growatt_ac_power
    register_type: read
    address: 35
    unit_of_measurement: "W"
    value_type: S_DWORD
    filters:
      - multiply: 0.1

  # 3. Điện áp lưới AC (V)
  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "Growatt Grid Voltage"
    id: growatt_grid_v
    register_type: read
    address: 38
    unit_of_measurement: "V"
    value_type: U_WORD
    filters:
      - multiply: 0.1

  # 4. Sản lượng điện hôm nay (kWh)
  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "Growatt Today Energy"
    id: growatt_today_kwh
    register_type: read
    address: 53
    unit_of_measurement: "kWh"
    value_type: U_DWORD
    filters:
      - multiply: 0.1

# Thanh ghi 3 điều khiển giới hạn công suất phát lưới (0 - 100%)
number:
  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "Growatt Power Limit Percent"
    id: growatt_power_limit_percent
    address: 3
    register_type: holding
    value_type: U_WORD
    min_value: 0
    max_value: 100
    step: 1
    unit_of_measurement: "%"
    mode: box

esphome:
  name: growatt-shine-phu
  friendly_name: "☀️ Growatt MIN 5000TL-X"
  on_boot:
    priority: -100
    then:
      - number.set:
          id: growatt_power_limit_percent
          value: 100

esp8266:
  board: esp01_1m

wifi:
  ssid: "TUAN BIEN"
  password: "76767676"
  manual_ip:
    static_ip: 192.168.1.50
    gateway: 192.168.1.1
    subnet: 255.255.255.0

  # Mạng Wi-Fi phụ dự phòng (tự phát khi mất kết nối mạng chính TUAN BIEN)
  ap:
    ssid: "Growatt-Shine-Phu"
    password: "12345678"

logger:
  baud_rate: 0

ota:
  platform: esphome

web_server:
  port: 80
  version: 2
  local: false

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
  # --- TỔNG QUAN & TRẠNG THÁI ---
  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "☀️ Tổng Công Suất PV"
    id: growatt_pv_power
    register_type: read
    address: 1
    unit_of_measurement: "W"
    accuracy_decimals: 0
    value_type: U_DWORD
    filters:
      - multiply: 0.1

  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "⚡ Công Suất Hòa Lưới AC"
    id: growatt_ac_power
    register_type: read
    address: 35
    unit_of_measurement: "W"
    accuracy_decimals: 0
    value_type: S_DWORD
    filters:
      - multiply: 0.1

  # --- CHUỖI PIN PV1 (W / V / A) ---
  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "🔆 PV1 - Công Suất"
    id: growatt_pv1_w
    register_type: read
    address: 5
    unit_of_measurement: "W"
    accuracy_decimals: 0
    value_type: U_DWORD
    filters:
      - multiply: 0.1

  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "🔆 PV1 - Điện Áp"
    id: growatt_pv1_v
    register_type: read
    address: 3
    unit_of_measurement: "V"
    accuracy_decimals: 1
    value_type: U_WORD
    filters:
      - multiply: 0.1

  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "🔆 PV1 - Dòng Điện"
    id: growatt_pv1_i
    register_type: read
    address: 4
    unit_of_measurement: "A"
    accuracy_decimals: 1
    value_type: U_WORD
    filters:
      - multiply: 0.1

  # --- CHUỖI PIN PV2 (W / V / A) ---
  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "🌤️ PV2 - Công Suất"
    id: growatt_pv2_w
    register_type: read
    address: 9
    unit_of_measurement: "W"
    accuracy_decimals: 0
    value_type: U_DWORD
    filters:
      - multiply: 0.1

  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "🌤️ PV2 - Điện Áp"
    id: growatt_pv2_v
    register_type: read
    address: 7
    unit_of_measurement: "V"
    accuracy_decimals: 1
    value_type: U_WORD
    filters:
      - multiply: 0.1

  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "🌤️ PV2 - Dòng Điện"
    id: growatt_pv2_i
    register_type: read
    address: 8
    unit_of_measurement: "A"
    accuracy_decimals: 1
    value_type: U_WORD
    filters:
      - multiply: 0.1

  # --- LƯỚI ĐIỆN AC (V / A / Hz) ---
  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "🔌 AC - Điện Áp Lưới"
    id: growatt_grid_v
    register_type: read
    address: 38
    unit_of_measurement: "V"
    accuracy_decimals: 1
    value_type: U_WORD
    filters:
      - multiply: 0.1

  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "🔌 AC - Dòng Điện Lưới"
    id: growatt_grid_i
    register_type: read
    address: 39
    unit_of_measurement: "A"
    accuracy_decimals: 1
    value_type: U_WORD
    filters:
      - multiply: 0.1

  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "〰️ AC - Tần Số Lưới"
    id: growatt_grid_hz
    register_type: read
    address: 37
    unit_of_measurement: "Hz"
    accuracy_decimals: 2
    value_type: U_WORD
    filters:
      - multiply: 0.01

  # --- SẢN LƯỢNG & NHIỆT ĐỘ ---
  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "📊 Sản Lượng Hôm Nay"
    id: growatt_today_kwh
    register_type: read
    address: 53
    unit_of_measurement: "kWh"
    accuracy_decimals: 1
    value_type: U_DWORD
    filters:
      - multiply: 0.1

  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "📈 Tổng Sản Lượng"
    id: growatt_total_kwh
    register_type: read
    address: 55
    unit_of_measurement: "kWh"
    accuracy_decimals: 1
    value_type: U_DWORD
    filters:
      - multiply: 0.1

  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "🌡️ Nhiệt Độ Biến Tần"
    id: growatt_temp
    register_type: read
    address: 93
    unit_of_measurement: "°C"
    accuracy_decimals: 1
    value_type: U_WORD
    filters:
      - multiply: 0.1

  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "ℹ️ Trạng Thái Máy"
    id: growatt_status
    register_type: read
    address: 0
    accuracy_decimals: 0
    value_type: U_WORD

# --- CÀI ĐẶT & ĐIỀU KHIỂN ---
number:
  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "🎛️ Giới Hạn Công Suất (%)"
    id: growatt_power_limit_percent
    address: 3
    register_type: holding
    value_type: U_WORD
    min_value: 0
    max_value: 100
    step: 1
    unit_of_measurement: "%"
    mode: box

switch:
  - platform: modbus_controller
    modbus_controller_id: growatt
    name: "🔘 Bật/Tắt Phát Lưới"
    id: growatt_on_off
    register_type: holding
    address: 0
    bitmask: 0x0001

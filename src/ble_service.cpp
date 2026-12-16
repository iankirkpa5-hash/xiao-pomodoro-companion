#include "ble_service.h"

#include <BLE2902.h>
#include <BLEAdvertisedDevice.h>
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <esp_coexist.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>
#include "app_state.h"
#include "config.h"
#include "microphone.h"
#include "pomodoro_timer.h"
#include "remote_control.h"
#include "stats.h"
#include "version.h"
#include "wifi_status.h"

namespace {
constexpr unsigned long BLE_STATUS_NOTIFY_MS = 1000;
constexpr unsigned long BLE_ADV_RESTART_DELAY_MS = 250;
constexpr int MAX_SCAN_DEVICES = 8;
constexpr int MAX_SCAN_TRACK = 32;
constexpr size_t MAX_BLE_CMD_LEN = 64;
constexpr size_t MAX_BLE_PROV_LEN = 112;

struct BleScanEntry {
  int32_t rssi;
  char addr[18];
  char name[24];
};

portMUX_TYPE ble_mux = portMUX_INITIALIZER_UNLOCKED;

BLEServer *ble_server = nullptr;
BLECharacteristic *status_char = nullptr;
BLECharacteristic *command_char = nullptr;
BLECharacteristic *result_char = nullptr;
BLECharacteristic *wifi_prov_char = nullptr;
BLEScan *ble_scanner = nullptr;

BleSnapshot snapshot = {
    false,
    false,
    false,
    0,
    false,
    -1,
    -127,
    "--",
    0,
    0,
    "ready",
};

// Shared state written from Bluedroid BTC task, consumed safely on main loop().
volatile bool pending_cmd_flag = false;
char pending_cmd_buf[MAX_BLE_CMD_LEN + 1] = "";

volatile bool pending_prov_flag = false;
char pending_prov_buf[MAX_BLE_PROV_LEN + 1] = "";
bool prov_waiting_scan = false;
uint32_t prov_scan_seq_before = 0;

volatile bool adv_restart_needed = false;
unsigned long adv_restart_at_ms = 0;
volatile bool conn_event_dirty = false;
volatile bool conn_event_is_connect = false;

volatile bool scan_complete_ready = false;
int32_t scan_result_total = 0;
int32_t scan_result_best_rssi = -127;
int scan_tracked_count = 0;
BleScanEntry scan_tracked[MAX_SCAN_TRACK];

unsigned long last_notify_ms = 0;
bool adv_desired = true;

void sanitizeBleName(char *out, size_t out_size, const std::string &raw) {
  if (out_size == 0) {
    return;
  }
  size_t pos = 0;
  for (size_t i = 0; i < raw.size() && pos + 1 < out_size; ++i) {
    const unsigned char ch = static_cast<unsigned char>(raw[i]);
    if (ch >= 33 && ch <= 126 && ch != '"' && ch != '\\') {
      out[pos++] = static_cast<char>(ch);
    } else if (ch == ' ') {
      out[pos++] = '_';
    }
  }
  if (pos == 0) {
    snprintf(out, out_size, "<unnamed>");
  } else {
    out[pos] = '\0';
  }
}

void buildCompactStatusJson(char *out, size_t out_size) {
  const WifiSnapshot &ws = wifi_snapshot();
  const PomodoroConfig &cfg = config_get();
  snprintf(
      out,
      out_size,
      "{\"m\":\"%s\",\"r\":%s,\"rem\":%lu,\"d\":%lu,\"f\":%lu,\"b\":%lu,"
      "\"mic\":\"%s\",\"sc\":\"%s\",\"w\":%s,\"ws\":\"%s\",\"ip\":\"%s\","
      "\"src\":\"%s\",\"rssi\":%ld,\"t\":\"%s\"}",
      modeLabel(),
      running ? "true" : "false",
      static_cast<unsigned long>(remaining_seconds),
      static_cast<unsigned long>(stats_completed_focus_count()),
      static_cast<unsigned long>(cfg.focus_minutes),
      static_cast<unsigned long>(cfg.brightness_percent),
      microphone_level_label(),
      remote_control_ui_screen_name(),
      ws.connected ? "true" : "false",
      wifi_state_short_label(),
      ws.ip,
      ws.cred_source ? ws.cred_source : "none",
      static_cast<long>(ws.connected ? ws.rssi_dbm : 0),
      ws.ntp_synced ? ws.local_time : "--:--:--");
}

class XiaoServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer *pServer) override {
    (void)pServer;
    taskENTER_CRITICAL(&ble_mux);
    snapshot.connected = true;
    snapshot.advertising = false;
    snapshot.client_count++;
    conn_event_is_connect = true;
    conn_event_dirty = true;
    taskEXIT_CRITICAL(&ble_mux);
  }

  void onDisconnect(BLEServer *pServer) override {
    (void)pServer;
    taskENTER_CRITICAL(&ble_mux);
    snapshot.connected = false;
    conn_event_is_connect = false;
    conn_event_dirty = true;
    if (adv_desired) {
      adv_restart_needed = true;
      adv_restart_at_ms = millis() + BLE_ADV_RESTART_DELAY_MS;
    }
    taskEXIT_CRITICAL(&ble_mux);
  }
};

class XiaoCommandCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *pCharacteristic) override {
    const std::string val = pCharacteristic->getValue();
    if (val.empty()) {
      return;
    }
    size_t len = val.size();
    if (len > MAX_BLE_CMD_LEN) {
      len = MAX_BLE_CMD_LEN;
    }
    while (len > 0 && (val[len - 1] == '\r' || val[len - 1] == '\n' || val[len - 1] == '\0')) {
      --len;
    }
    if (len == 0) {
      return;
    }

    taskENTER_CRITICAL(&ble_mux);
    memcpy(pending_cmd_buf, val.data(), len);
    pending_cmd_buf[len] = '\0';
    pending_cmd_flag = true;
    taskEXIT_CRITICAL(&ble_mux);
  }
};

class XiaoWifiProvCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *pCharacteristic) override {
    const std::string val = pCharacteristic->getValue();
    if (val.empty()) {
      return;
    }
    size_t len = val.size();
    if (len > MAX_BLE_PROV_LEN) {
      len = MAX_BLE_PROV_LEN;
    }
    while (len > 0 && (val[len - 1] == '\r' || val[len - 1] == '\0')) {
      --len;
    }
    if (len == 0) {
      return;
    }
    taskENTER_CRITICAL(&ble_mux);
    memcpy(pending_prov_buf, val.data(), len);
    pending_prov_buf[len] = '\0';
    pending_prov_flag = true;
    taskEXIT_CRITICAL(&ble_mux);
  }
};

void notifyWifiProvJson(const char *json_str) {
  if (wifi_prov_char == nullptr || json_str == nullptr) {
    return;
  }
  wifi_prov_char->setValue(json_str);
  if (snapshot.connected) {
    wifi_prov_char->notify();
  }
}

class XiaoAdvertisedDeviceCallbacks : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice dev) override {
    const int32_t rssi = static_cast<int32_t>(dev.getRSSI());
    const std::string addr_str = dev.getAddress().toString();
    char clean_name[24];
    sanitizeBleName(clean_name, sizeof(clean_name), dev.haveName() ? dev.getName() : "");

    taskENTER_CRITICAL(&ble_mux);
    if (!snapshot.scan_in_progress) {
      taskEXIT_CRITICAL(&ble_mux);
      return;
    }

    int existing = -1;
    for (int i = 0; i < scan_tracked_count; ++i) {
      if (strcmp(scan_tracked[i].addr, addr_str.c_str()) == 0) {
        existing = i;
        break;
      }
    }

    if (existing >= 0) {
      if (rssi > scan_tracked[existing].rssi) {
        scan_tracked[existing].rssi = rssi;
      }
      if (strcmp(scan_tracked[existing].name, "<unnamed>") == 0 &&
          strcmp(clean_name, "<unnamed>") != 0) {
        strncpy(scan_tracked[existing].name, clean_name, sizeof(scan_tracked[existing].name) - 1);
        scan_tracked[existing].name[sizeof(scan_tracked[existing].name) - 1] = '\0';
      }
    } else {
      scan_result_total++;
      if (scan_tracked_count < MAX_SCAN_TRACK) {
        BleScanEntry &entry = scan_tracked[scan_tracked_count++];
        entry.rssi = rssi;
        strncpy(entry.addr, addr_str.c_str(), sizeof(entry.addr) - 1);
        entry.addr[sizeof(entry.addr) - 1] = '\0';
        strncpy(entry.name, clean_name, sizeof(entry.name) - 1);
        entry.name[sizeof(entry.name) - 1] = '\0';
      }
    }

    if (rssi > scan_result_best_rssi) {
      scan_result_best_rssi = rssi;
    }
    taskEXIT_CRITICAL(&ble_mux);
  }
};

void onBleScanComplete(BLEScanResults results) {
  (void)results;
  if (ble_scanner != nullptr) {
    ble_scanner->clearResults();
  }
  taskENTER_CRITICAL(&ble_mux);
  scan_complete_ready = true;
  taskEXIT_CRITICAL(&ble_mux);
}

void startAdvertisingNow() {
  if (!snapshot.initialized) {
    return;
  }
  BLEAdvertising *adv = BLEDevice::getAdvertising();
  adv->start();
  snapshot.advertising = true;
}

void stopAdvertisingNow() {
  if (!snapshot.initialized) {
    return;
  }
  BLEAdvertising *adv = BLEDevice::getAdvertising();
  adv->stop();
  snapshot.advertising = false;
}

const char *bleStateName() {
  if (!snapshot.initialized) return "off";
  if (snapshot.scan_in_progress) return "scanning";
  if (snapshot.connected) return "connected";
  if (snapshot.advertising) return "adv";
  return "idle";
}

void printBleStatus() {
  Serial.printf(
      "BLE STATUS state=%s name=%s clients=%lu adv=%s cmds=%lu rej=%lu "
      "scan_count=%ld best_rssi=%ld\n",
      bleStateName(),
      BLE_DEVICE_NAME,
      static_cast<unsigned long>(snapshot.client_count),
      adv_desired ? "on" : "off",
      static_cast<unsigned long>(snapshot.cmds_handled),
      static_cast<unsigned long>(snapshot.cmds_rejected),
      static_cast<long>(snapshot.scan_dev_count),
      static_cast<long>(snapshot.scan_best_rssi));
}
}  // namespace

void ble_service_begin() {
  BLEDevice::init(BLE_DEVICE_NAME);
  BLEDevice::setMTU(247);

  ble_server = BLEDevice::createServer();
  ble_server->setCallbacks(new XiaoServerCallbacks());

  BLEService *service = ble_server->createService(BLE_SERVICE_UUID);

  status_char = service->createCharacteristic(
      BLE_STATUS_CHAR_UUID,
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  status_char->addDescriptor(new BLE2902());

  command_char = service->createCharacteristic(
      BLE_COMMAND_CHAR_UUID,
      BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  command_char->setCallbacks(new XiaoCommandCallbacks());

  result_char = service->createCharacteristic(
      BLE_RESULT_CHAR_UUID,
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  result_char->addDescriptor(new BLE2902());
  result_char->setValue("{\"ok\":true,\"applied\":false,\"reason\":\"ready\"}");

  wifi_prov_char = service->createCharacteristic(
      BLE_WIFI_PROV_CHAR_UUID,
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE |
          BLECharacteristic::PROPERTY_WRITE_NR | BLECharacteristic::PROPERTY_NOTIFY);
  wifi_prov_char->addDescriptor(new BLE2902());
  wifi_prov_char->setCallbacks(new XiaoWifiProvCallbacks());
  wifi_prov_char->setValue("{\"t\":\"cfg\",\"ok\":true,\"msg\":\"ready\"}");

  char init_status[220];
  buildCompactStatusJson(init_status, sizeof(init_status));
  status_char->setValue(init_status);

  service->start();

  BLEAdvertising *adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(BLE_SERVICE_UUID);
  adv->setScanResponse(true);
  adv->setMinPreferred(0x06);
  adv->setMaxPreferred(0x12);

  ble_scanner = BLEDevice::getScan();
  ble_scanner->setAdvertisedDeviceCallbacks(new XiaoAdvertisedDeviceCallbacks(), true);
  ble_scanner->setActiveScan(true);
  ble_scanner->setInterval(100);
  ble_scanner->setWindow(80);
  esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);

  snapshot.initialized = true;
  adv_desired = true;
  startAdvertisingNow();

  Serial.printf("BLE ready name=%s adv=on\n", BLE_DEVICE_NAME);
}

void ble_service_update(unsigned long now) {
  if (!snapshot.initialized) {
    return;
  }

  // 1. Log connect/disconnect transitions safely from main loop.
  bool log_conn = false;
  bool is_conn = false;
  taskENTER_CRITICAL(&ble_mux);
  if (conn_event_dirty) {
    log_conn = true;
    is_conn = conn_event_is_connect;
    conn_event_dirty = false;
  }
  taskEXIT_CRITICAL(&ble_mux);
  if (log_conn) {
    Serial.printf("BLE %s\n", is_conn ? "connected" : "disconnected");
    if (is_conn && status_char != nullptr) {
      char status_json[220];
      buildCompactStatusJson(status_json, sizeof(status_json));
      status_char->setValue(status_json);
      status_char->notify();
      last_notify_ms = now;
    }
  }

  // 2. Restart advertising cleanly after disconnect if desired.
  bool do_restart_adv = false;
  taskENTER_CRITICAL(&ble_mux);
  if (adv_restart_needed && !snapshot.connected &&
      static_cast<long>(now - adv_restart_at_ms) >= 0) {
    adv_restart_needed = false;
    do_restart_adv = adv_desired;
  }
  taskEXIT_CRITICAL(&ble_mux);
  if (do_restart_adv) {
    startAdvertisingNow();
    Serial.println("BLE advertising restarted");
  }

  // 3. Process queued BLE GATT command safely on main loop.
  char cmd_copy[MAX_BLE_CMD_LEN + 1] = "";
  bool has_cmd = false;
  taskENTER_CRITICAL(&ble_mux);
  if (pending_cmd_flag) {
    strncpy(cmd_copy, pending_cmd_buf, sizeof(cmd_copy) - 1);
    cmd_copy[sizeof(cmd_copy) - 1] = '\0';
    pending_cmd_flag = false;
    has_cmd = true;
  }
  taskEXIT_CRITICAL(&ble_mux);

  if (has_cmd) {
    const RemoteCommandResult res = remote_control_dispatch_text(cmd_copy, "ble");
    if (res.ok) {
      snapshot.cmds_handled++;
    } else {
      snapshot.cmds_rejected++;
    }
    strncpy(snapshot.last_cmd_reason, res.reason ? res.reason : "ok",
            sizeof(snapshot.last_cmd_reason) - 1);
    snapshot.last_cmd_reason[sizeof(snapshot.last_cmd_reason) - 1] = '\0';

    if (result_char != nullptr) {
      char resp[128];
      snprintf(
          resp,
          sizeof(resp),
          "{\"ok\":%s,\"applied\":%s,\"reason\":\"%s\"}",
          res.ok ? "true" : "false",
          res.applied ? "true" : "false",
          res.reason ? res.reason : "ok");
      result_char->setValue(resp);
      if (snapshot.connected) {
        result_char->notify();
      }
    }
    if (snapshot.connected && status_char != nullptr) {
      char status_json[220];
      buildCompactStatusJson(status_json, sizeof(status_json));
      status_char->setValue(status_json);
      status_char->notify();
      last_notify_ms = now;
    }
  }

  // 3b. Process queued BLE Wi-Fi provisioning command safely on main loop.
  char prov_copy[MAX_BLE_PROV_LEN + 1] = "";
  bool has_prov = false;
  taskENTER_CRITICAL(&ble_mux);
  if (pending_prov_flag) {
    strncpy(prov_copy, pending_prov_buf, sizeof(prov_copy) - 1);
    prov_copy[sizeof(prov_copy) - 1] = '\0';
    memset(pending_prov_buf, 0, sizeof(pending_prov_buf));
    pending_prov_flag = false;
    has_prov = true;
  }
  taskEXIT_CRITICAL(&ble_mux);

  if (has_prov) {
    if (strcmp(prov_copy, "SCAN") == 0) {
      prov_scan_seq_before = wifi_snapshot().scan_seq;
      if (wifi_start_scan()) {
        prov_waiting_scan = true;
        notifyWifiProvJson("{\"t\":\"cfg\",\"ok\":true,\"msg\":\"Scanning 2.4 GHz...\"}");
      } else {
        notifyWifiProvJson("{\"t\":\"cfg\",\"ok\":false,\"msg\":\"scan_busy\"}");
      }
    } else if (strcmp(prov_copy, "CLEAR") == 0) {
      wifi_clear_saved_credentials();
      notifyWifiProvJson("{\"t\":\"cfg\",\"ok\":true,\"msg\":\"Cleared NVS Wi-Fi\"}");
    } else if (strncmp(prov_copy, "SET\n", 4) == 0) {
      char *ssid_part = prov_copy + 4;
      char *nl = strchr(ssid_part, '\n');
      const char *pass_part = "";
      if (nl != nullptr) {
        *nl = '\0';
        pass_part = nl + 1;
      }
      char err_msg[32] = "";
      const bool ok = wifi_set_credentials(ssid_part, pass_part, err_msg, sizeof(err_msg));
      char resp[96];
      snprintf(resp, sizeof(resp), "{\"t\":\"cfg\",\"ok\":%s,\"msg\":\"%s\"}",
               ok ? "true" : "false",
               ok ? "Saved & connecting..." : (err_msg[0] ? err_msg : "invalid_creds"));
      notifyWifiProvJson(resp);
    } else {
      notifyWifiProvJson("{\"t\":\"cfg\",\"ok\":false,\"msg\":\"bad_prov_cmd\"}");
    }
    memset(prov_copy, 0, sizeof(prov_copy));
  }

  if (prov_waiting_scan && wifi_snapshot().scan_seq != prov_scan_seq_before) {
    prov_waiting_scan = false;
    char scan_json[224];
    if (wifi_format_scan_json(scan_json, sizeof(scan_json)) > 0) {
      notifyWifiProvJson(scan_json);
    }
  }

  // 4. Finalize async BLE scan results safely on main loop.
  bool finished_scan = false;
  int32_t total = 0;
  int32_t best_rssi = -127;
  int tracked_n = 0;
  BleScanEntry local_copy[MAX_SCAN_TRACK];

  taskENTER_CRITICAL(&ble_mux);
  if (scan_complete_ready) {
    scan_complete_ready = false;
    finished_scan = true;
    snapshot.scan_in_progress = false;
    total = scan_result_total;
    best_rssi = scan_result_best_rssi;
    tracked_n = scan_tracked_count;
    for (int i = 0; i < tracked_n; ++i) {
      local_copy[i] = scan_tracked[i];
    }
  }
  taskEXIT_CRITICAL(&ble_mux);

  if (finished_scan) {
    esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);

    int top_idx[MAX_SCAN_DEVICES];
    int top_n = 0;
    for (int i = 0; i < tracked_n; ++i) {
      int pos = top_n;
      while (pos > 0 && local_copy[i].rssi > local_copy[top_idx[pos - 1]].rssi) {
        if (pos < MAX_SCAN_DEVICES) {
          top_idx[pos] = top_idx[pos - 1];
        }
        --pos;
      }
      if (pos < MAX_SCAN_DEVICES) {
        top_idx[pos] = i;
        if (top_n < MAX_SCAN_DEVICES) {
          ++top_n;
        }
      }
    }

    snapshot.scan_dev_count = total;
    snapshot.scan_best_rssi = best_rssi;
    if (top_n > 0) {
      strncpy(snapshot.scan_best_name, local_copy[top_idx[0]].name,
              sizeof(snapshot.scan_best_name) - 1);
      snapshot.scan_best_name[sizeof(snapshot.scan_best_name) - 1] = '\0';
    } else {
      snprintf(snapshot.scan_best_name, sizeof(snapshot.scan_best_name), "--");
    }

    Serial.printf("BLE SCAN DONE count=%ld best_rssi=%ld\n",
                  static_cast<long>(total), static_cast<long>(best_rssi));
    for (int rank = 0; rank < top_n; ++rank) {
      const BleScanEntry &dev = local_copy[top_idx[rank]];
      Serial.printf("BLE DEV %d rssi=%ld addr=%s name=%s\n",
                    rank + 1,
                    static_cast<long>(dev.rssi),
                    dev.addr,
                    dev.name);
    }
  }

  // 5. Periodic 1 Hz GATT status notify when a BLE client is connected.
  if (snapshot.connected && status_char != nullptr &&
      now - last_notify_ms >= BLE_STATUS_NOTIFY_MS) {
    last_notify_ms = now;
    char status_json[220];
    buildCompactStatusJson(status_json, sizeof(status_json));
    status_char->setValue(status_json);
    status_char->notify();
  }
}

const BleSnapshot &ble_snapshot() {
  return snapshot;
}

const char *ble_state_short_label() {
  if (!snapshot.initialized) return "OFF";
  if (snapshot.scan_in_progress) return "SCAN";
  if (snapshot.connected) return "CONN";
  if (snapshot.advertising) return "ADV";
  return "IDLE";
}

bool ble_start_scan(uint32_t duration_sec) {
  if (!snapshot.initialized || ble_scanner == nullptr) {
    Serial.println("BLE SCAN ERR OFF");
    return false;
  }
  if (snapshot.scan_in_progress) {
    Serial.println("BLE SCAN BUSY");
    return false;
  }
  if (duration_sec < 1 || duration_sec > 8) {
    duration_sec = 3;
  }

  wifi_yield_radio_if_offline((duration_sec + 1UL) * 1000UL);
  esp_coex_preference_set(ESP_COEX_PREFER_BT);

  taskENTER_CRITICAL(&ble_mux);
  scan_complete_ready = false;
  scan_result_total = 0;
  scan_result_best_rssi = -127;
  scan_tracked_count = 0;
  snapshot.scan_in_progress = true;
  taskEXIT_CRITICAL(&ble_mux);

  const bool started = ble_scanner->start(duration_sec, onBleScanComplete, false);
  if (started) {
    Serial.printf("BLE SCAN STARTED sec=%lu\n", static_cast<unsigned long>(duration_sec));
    return true;
  }
  taskENTER_CRITICAL(&ble_mux);
  snapshot.scan_in_progress = false;
  taskEXIT_CRITICAL(&ble_mux);
  esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);
  Serial.println("BLE SCAN ERR START");
  return false;
}

void ble_set_advertising(bool enabled) {
  adv_desired = enabled;
  if (!snapshot.initialized) {
    return;
  }
  if (enabled) {
    if (!snapshot.connected) {
      startAdvertisingNow();
    }
    Serial.println("BLE ADV ON");
  } else {
    adv_restart_needed = false;
    stopAdvertisingNow();
    Serial.println("BLE ADV OFF");
  }
}

bool ble_handle_command(const char *line) {
  if (line == nullptr) {
    return false;
  }
  if (strncmp(line, "BLE", 3) != 0 || (line[3] != '\0' && line[3] != ' ')) {
    return false;
  }

  if (strcmp(line, "BLE STATUS") == 0) {
    printBleStatus();
    return true;
  }
  if (strcmp(line, "BLE SCAN") == 0) {
    ble_start_scan(3);
    return true;
  }
  if (strcmp(line, "BLE ADV ON") == 0) {
    ble_set_advertising(true);
    return true;
  }
  if (strcmp(line, "BLE ADV OFF") == 0) {
    ble_set_advertising(false);
    return true;
  }

  Serial.println("BLE ERR BAD_CMD");
  return true;
}

void ble_reject_command() {
  Serial.println("BLE ERR BAD_CMD");
}

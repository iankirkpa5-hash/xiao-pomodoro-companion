#pragma once

#include <Arduino.h>
#include <stdint.h>

constexpr const char *BLE_DEVICE_NAME = "XIAO-Pomodoro";
constexpr const char *BLE_SERVICE_UUID = "7869616f-706f-4d6f-8001-000000000001";
constexpr const char *BLE_STATUS_CHAR_UUID = "7869616f-706f-4d6f-8001-000000000002";
constexpr const char *BLE_COMMAND_CHAR_UUID = "7869616f-706f-4d6f-8001-000000000003";
constexpr const char *BLE_RESULT_CHAR_UUID = "7869616f-706f-4d6f-8001-000000000004";
constexpr const char *BLE_WIFI_PROV_CHAR_UUID = "7869616f-706f-4d6f-8001-000000000005";

struct BleSnapshot {
  bool initialized;
  bool advertising;
  bool connected;
  uint32_t client_count;
  bool scan_in_progress;
  int32_t scan_dev_count;
  int32_t scan_best_rssi;
  char scan_best_name[24];
  uint32_t cmds_handled;
  uint32_t cmds_rejected;
  char last_cmd_reason[24];
};

// Initialize BLE 5.0 GATT peripheral ("XIAO-Pomodoro") sharing the 2.4 GHz antenna.
void ble_service_begin();

// Non-blocking main-loop service: executes queued BLE commands safely on the main
// loop, emits 1 Hz status notifications when connected, and finalizes async scans.
void ble_service_update(unsigned long now);

// Read snapshot for UI / diagnostics.
const BleSnapshot &ble_snapshot();
const char *ble_state_short_label();

// On-demand diagnostics & controls.
bool ble_start_scan(uint32_t duration_sec = 3);
void ble_set_advertising(bool enabled);

// Serial command handler for "BLE ..." commands.
bool ble_handle_command(const char *line);
void ble_reject_command();

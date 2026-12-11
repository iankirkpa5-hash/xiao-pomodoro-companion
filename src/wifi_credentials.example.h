#pragma once

// Copy this file to src/wifi_credentials.h and fill in a local 2.4 GHz network.
// The real file is ignored by Git; never commit SSID/password/webhook secrets.
#define WIFI_SSID "your-2.4ghz-ssid"
#define WIFI_PASSWORD "your-password"

// Optional default outbound webhook endpoint (can also be set at runtime via
// serial command: WEBHOOK SET http://192.168.x.x:8787/events).
#define WEBHOOK_URL ""

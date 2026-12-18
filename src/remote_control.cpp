#include "remote_control.h"

#include <ESPmDNS.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>
#include "ai_voice_client.h"
#include "app_state.h"
#include "camera_capture.h"
#include "config.h"
#include "microphone.h"
#include "pcm_capture.h"
#include "pomodoro_timer.h"
#include "stats.h"
#include "version.h"
#include "webhook_client.h"
#include "wifi_status.h"

namespace {
constexpr uint16_t HTTP_PORT = 80;
constexpr uint16_t STREAM_PORT = 81;
constexpr const char *MDNS_HOSTNAME = "xiao-pomodoro";
constexpr size_t MAX_BODY_LEN = 256;
constexpr uint32_t STREAM_MAX_MS = 60000;        // 60s hard thermal cap.
constexpr int32_t STREAM_MAX_TEMP_DECI_C = 720;  // 72.0 C safety cutoff.
constexpr size_t STREAM_BUF_BYTES = 65536;       // 64 KiB PSRAM frame copy buffer.

WebServer server(HTTP_PORT);
WiFiServer stream_server(STREAM_PORT);
RemoteDeviceHooks device_hooks = {nullptr, nullptr, nullptr};
bool server_started = false;
bool stream_server_started = false;
bool mdns_started = false;
uint32_t commands_handled = 0;
uint32_t commands_rejected = 0;
uint32_t camera_snapshots_served = 0;

volatile bool stream_stop_requested = false;
volatile bool stream_running = false;
volatile uint16_t stream_fps_x10 = 0;
volatile uint32_t stream_remaining_s = 0;
volatile int32_t stream_temp_deci_c = -9990;

// Self-contained responsive dashboard stored in Flash (PROGMEM).
const char DASHBOARD_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>XIAO Pomodoro Companion</title>
<style>
:root{--bg:#08101c;--card:#101c2e;--border:#233854;--ink:#eef5fb;--muted:#93adc7;--teal:#2696b2;--green:#4aac68;--amber:#f4b654;--red:#e55b52}
*{box-sizing:border-box}
body{margin:0;font-family:system-ui,-apple-system,Segoe UI,Roboto,sans-serif;background:var(--bg);color:var(--ink);padding:16px;display:flex;justify-content:center}
.wrap{width:100%;max-width:440px;display:flex;flex-direction:column;gap:12px}
.card{background:var(--card);border:1px solid var(--border);border-radius:16px;padding:16px}
.top{display:flex;justify-content:space-between;align-items:center}
.title{font-size:15px;font-weight:700;letter-spacing:.3px}
.pill{font-size:12px;padding:3px 9px;border-radius:999px;background:#192c46;color:var(--muted)}
.pill.ok{background:rgba(74,172,104,.18);color:#7ae29b}
.clock{text-align:center;padding:12px 0 4px}
.mode{font-size:14px;color:var(--amber);text-transform:uppercase;letter-spacing:1.2px;font-weight:700}
.time{font-size:56px;font-weight:800;font-variant-numeric:tabular-nums;line-height:1.1;margin:4px 0}
.sub{font-size:13px;color:var(--muted)}
.grid{display:grid;grid-template-columns:repeat(3,1fr);gap:8px;margin-top:10px}
.stat{background:#0b1524;border:1px solid #1b2d45;border-radius:10px;padding:8px;text-align:center}
.stat b{display:block;font-size:15px;margin-top:2px}
.stat span{font-size:11px;color:var(--muted)}
.row{display:flex;gap:8px;flex-wrap:wrap}
button{flex:1;min-width:86px;border:1px solid var(--border);background:#16263d;color:var(--ink);padding:10px 12px;border-radius:10px;font-size:13px;font-weight:600;cursor:pointer}
button:active{transform:scale(.98)}
button.primary{background:var(--teal);border-color:var(--teal);color:#06121c}
button.warn{background:rgba(229,91,82,.16);border-color:rgba(229,91,82,.45);color:#ff9e98}
.label{font-size:12px;color:var(--muted);margin:10px 0 6px}
input[type=text],input[type=password],select{flex:2;min-width:120px;background:#0b1524;border:1px solid var(--border);color:var(--ink);border-radius:10px;padding:10px 12px;font-size:13px}
.ap-list{display:flex;flex-direction:column;gap:6px;margin-top:8px}
.ap-item{display:flex;justify-content:space-between;align-items:center;width:100%;text-align:left;background:#0b1524;border:1px solid #1b2d45;padding:8px 10px;border-radius:10px;font-size:12px;color:var(--ink);cursor:pointer}
.ap-meta{color:var(--muted);font-variant-numeric:tabular-nums}
.cam-box{margin-top:10px;background:#0b1524;border:1px solid #1b2d45;border-radius:12px;overflow:hidden;text-align:center}
.cam-box img{display:none;width:100%;height:auto;vertical-align:middle}
.cam-meta{font-size:12px;color:var(--muted);padding:10px}
.toast{font-size:12px;color:var(--muted);min-height:18px;text-align:center}
</style>
</head>
<body>
<div class="wrap">
  <div class="card">
    <div class="top">
      <div class="title">XIAO Pomodoro</div>
      <div id="netPill" class="pill">Loading...</div>
    </div>
    <div class="clock">
      <div id="mode" class="mode">--</div>
      <div id="timer" class="time">--:--</div>
      <div id="stateLine" class="sub">Screen: --</div>
    </div>
    <div class="grid">
      <div class="stat"><span>Done</span><b id="done">-</b></div>
      <div class="stat"><span>Mic</span><b id="mic">-</b></div>
      <div class="stat"><span>RSSI</span><b id="rssi">-</b></div>
    </div>
    <div class="grid">
      <div class="stat"><span>Focus</span><b id="focusMin">-</b></div>
      <div class="stat"><span>Bright</span><b id="bright">-</b></div>
      <div class="stat"><span>NTP</span><b id="ntp">-</b></div>
    </div>
  </div>

  <div class="card">
    <div class="row">
      <button class="primary" onclick="sendCmd('START')">Start</button>
      <button onclick="sendCmd('PAUSE')">Pause</button>
      <button class="warn" onclick="sendCmd('RESET')">Reset</button>
    </div>
    <div class="label">Focus Duration</div>
    <div class="row">
      <button onclick="sendCmd('SET_FOCUS_25')">25 min</button>
      <button onclick="sendCmd('SET_FOCUS_45')">45 min</button>
      <button onclick="sendCmd('SET_FOCUS_50')">50 min</button>
    </div>
    <div class="label">Screen Brightness</div>
    <div class="row">
      <button onclick="sendCmd('SET_BRIGHTNESS_30')">30%</button>
      <button onclick="sendCmd('SET_BRIGHTNESS_60')">60%</button>
      <button onclick="sendCmd('SET_BRIGHTNESS_100')">100%</button>
    </div>
    <div class="label">Show Message on Round Display (ASCII, max 32 chars)</div>
    <div class="row">
      <input id="msg" type="text" maxlength="32" placeholder="Take a short break">
      <button class="primary" style="flex:0 0 auto" onclick="sendMsg()">Send</button>
    </div>
    <div class="label">Stats</div>
    <div class="row">
      <button class="warn" onclick="sendCmd('CLEAR_STATS')">Clear Done Counter</button>
    </div>
  </div>

  <div class="card">
    <div class="top">
      <div class="title">Wireless Camera (On-Demand)</div>
      <div id="camPill" class="pill">Auto-Off</div>
    </div>
    <div class="row" style="margin-top:10px">
      <select id="camSize" style="flex:1;min-width:110px">
        <option value="QVGA" selected>QVGA 320x240</option>
        <option value="VGA">VGA 640x480</option>
        <option value="SVGA">SVGA 800x600</option>
        <option value="UXGA">UXGA 1600x1200</option>
      </select>
      <button id="btnLive" class="primary" onclick="toggleLive()">Live</button>
      <button id="btnSnap" onclick="takePhoto()">Photo</button>
      <button id="btnSave" style="flex:0 0 auto;min-width:64px" onclick="savePhoto()" disabled>Save</button>
    </div>
    <div class="cam-box">
      <img id="camImg" alt="XIAO Camera View">
      <div id="camMeta" class="cam-meta">Off at idle · Live capped at 60s · Auto-deinit on stop</div>
    </div>
  </div>

  <div class="card">
    <div class="top">
      <div class="title">Wi-Fi &amp; Antenna Setup</div>
      <div id="wifiSrcPill" class="pill">--</div>
    </div>
    <div id="wifiMeta" class="sub" style="margin-top:8px">IP: -- · Net: --</div>
    <div class="row" style="margin-top:10px">
      <button class="primary" onclick="scanWifi()">Scan 2.4G Wi-Fi</button>
      <button onclick="runNetCheck()">Net Check</button>
      <button class="warn" onclick="clearWifi()">Reset Default</button>
    </div>
    <div id="apList" class="ap-list"></div>
    <div class="label">Wi-Fi SSID (2.4 GHz)</div>
    <div class="row">
      <input id="wSsid" type="text" maxlength="32" placeholder="Tap scanned Wi-Fi or type SSID">
    </div>
    <div class="label">Wi-Fi Password (blank for open AP, 8-63 chars for WPA2)</div>
    <div class="row">
      <input id="wPass" type="password" maxlength="63" placeholder="Enter Wi-Fi password">
      <button style="flex:0 0 auto;min-width:60px" onclick="toggleWPass()">Show</button>
    </div>
    <div class="row" style="margin-top:10px">
      <button class="primary" onclick="connectWifi()">Save &amp; Connect Wi-Fi</button>
    </div>
  </div>
  <div id="toast" class="toast">Ready</div>
</div>
<script>
const $=id=>document.getElementById(id);
let lastBlobUrl=null;
let liveUiActive=false;
function fmt(s){const m=Math.floor(s/60),r=s%60;return String(m).padStart(2,'0')+':'+String(r).padStart(2,'0');}
async function poll(){
  try{
    const res=await fetch('/api/status',{cache:'no-store'});
    const d=await res.json();
    $('mode').textContent=d.mode+' · '+(d.running?'RUN':'PAUSE');
    $('timer').textContent=fmt(d.remaining);
    $('stateLine').textContent='Screen: '+d.ui_screen+' · '+d.version;
    $('done').textContent=d.done;
    $('mic').textContent=d.mic;
    $('rssi').textContent=d.wifi.rssi+' dBm';
    $('focusMin').textContent=d.focus_minutes+'m';
    $('bright').textContent=d.brightness+'%';
    $('ntp').textContent=d.wifi.ntp_synced?d.wifi.time.slice(11,19):'Syncing';
    $('netPill').textContent='Wi-Fi OK · Ch '+d.wifi.channel;
    $('netPill').className='pill ok';
    $('wifiSrcPill').textContent='Src: '+(d.wifi.cred_source||'-');
    $('wifiMeta').textContent='IP: '+d.wifi.ip+' · GW: '+d.wifi.gateway+' · Net: '+d.wifi.net_detail;
    if(d.camera){
      if(d.camera.streaming){
        const fps=(d.camera.fps_x10/10).toFixed(1);
        const tc=d.camera.temp_c_x10>-500?((d.camera.temp_c_x10/10).toFixed(1)+'C'):'--';
        $('camPill').textContent='LIVE '+d.camera.remaining_s+'s';
        $('camPill').className='pill ok';
        $('camMeta').textContent='LIVE · '+fps+' fps · '+d.camera.remaining_s+'s left · '+tc;
        $('btnLive').textContent='Stop';
        $('btnLive').className='warn';
        $('btnSnap').disabled=true;
        liveUiActive=true;
      }else if(liveUiActive){
        liveUiActive=false;
        $('camPill').textContent='Auto-Off';
        $('camPill').className='pill';
        $('btnLive').textContent='Live';
        $('btnLive').className='primary';
        $('btnSnap').disabled=false;
        $('camMeta').textContent='Stream ended (camera deinitialized)';
      }
    }
  }catch(e){
    $('netPill').textContent='Disconnected';
    $('netPill').className='pill';
  }
}
async function sendCmd(action,text){
  $('toast').textContent='Sending '+action+'...';
  try{
    const body=text!==undefined?{action,text}:{action};
    const res=await fetch('/api/command',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)});
    const d=await res.json();
    $('toast').textContent=d.ok?(action+': '+(d.applied?'applied':d.reason)):('Rejected: '+(d.reason||d.error));
    poll();
  }catch(e){
    $('toast').textContent='Request failed';
  }
}
function sendMsg(){
  const t=$('msg').value.trim();
  if(!t){$('toast').textContent='Enter a message first';return;}
  sendCmd('SHOW_MESSAGE',t);
}
function toggleLive(){
  if(liveUiActive){
    stopLive();
  }else{
    startLive();
  }
}
function startLive(){
  const sel=$('camSize').value;
  const streamSize=(sel==='VGA')?'VGA':'QVGA';
  const img=$('camImg');
  liveUiActive=true;
  $('btnLive').textContent='Stop';
  $('btnLive').className='warn';
  $('btnSnap').disabled=true;
  $('btnSave').disabled=true;
  $('camPill').textContent='Starting...';
  $('camMeta').textContent='Starting '+streamSize+' MJPEG live stream (60s cap)...';
  img.style.display='block';
  img.src='http://'+location.hostname+':81/stream?size='+streamSize+'&t='+Date.now();
}
async function stopLive(){
  liveUiActive=false;
  const img=$('camImg');
  img.removeAttribute('src');
  img.style.display='none';
  $('btnLive').textContent='Live';
  $('btnLive').className='primary';
  $('btnSnap').disabled=false;
  $('camPill').textContent='Auto-Off';
  $('camPill').className='pill';
  $('camMeta').textContent='Stopped (camera deinitialized)';
  try{await fetch('/api/camera/stream/stop',{method:'POST'});}catch(_){}
}
async function takePhoto(){
  if(liveUiActive){await stopLive();}
  const size=$('camSize').value;
  $('btnSnap').disabled=true;
  $('camMeta').textContent='Capturing '+size+' JPEG...';
  try{
    const res=await fetch('/api/camera/snapshot?size='+encodeURIComponent(size)+'&t='+Date.now(),{cache:'no-store'});
    if(!res.ok){
      let msg='HTTP '+res.status;
      try{const e=await res.json();msg=e.reason||msg;}catch(_){}
      $('camMeta').textContent='Snapshot unavailable: '+msg;
      $('toast').textContent='Camera: '+msg;
      return;
    }
    const blob=await res.blob();
    if(lastBlobUrl)URL.revokeObjectURL(lastBlobUrl);
    lastBlobUrl=URL.createObjectURL(blob);
    const img=$('camImg');
    img.src=lastBlobUrl;
    img.style.display='block';
    const w=res.headers.get('X-Camera-Width')||'?';
    const h=res.headers.get('X-Camera-Height')||'?';
    const ms=res.headers.get('X-Camera-Capture-Ms')||'?';
    const tc=res.headers.get('X-Camera-Temp-C')||'--';
    const kb=(blob.size/1024).toFixed(1);
    $('camMeta').textContent=w+'x'+h+' · '+kb+' KB · '+ms+' ms · '+tc+'C (deinitialized)';
    $('btnSave').disabled=false;
    $('toast').textContent='Photo captured ('+kb+' KB)';
  }catch(e){
    $('camMeta').textContent='Request failed';
    $('toast').textContent='Camera request failed';
  }finally{
    $('btnSnap').disabled=false;
  }
}
function savePhoto(){
  if(!lastBlobUrl)return;
  const a=document.createElement('a');
  a.href=lastBlobUrl;
  a.download='xiao-'+Date.now()+'.jpg';
  a.click();
}
function toggleWPass(){
  const el=$('wPass');
  el.type=el.type==='password'?'text':'password';
}
function renderAps(aps){
  const box=$('apList');
  box.innerHTML='';
  if(!aps||!aps.length){box.innerHTML='<div class="sub">No 2.4 GHz APs found</div>';return;}
  aps.forEach(ap=>{
    const b=document.createElement('button');
    b.className='ap-item';b.type='button';
    const l=document.createElement('span');l.textContent=(ap.o?'[Open] ':'[Lock] ')+ap.s;
    const r=document.createElement('span');r.className='ap-meta';r.textContent=ap.r+' dBm · Ch '+ap.c;
    b.appendChild(l);b.appendChild(r);
    b.onclick=()=>{$('wSsid').value=ap.s;$('wPass').focus();$('toast').textContent='Selected '+ap.s;};
    box.appendChild(b);
  });
}
async function scanWifi(){
  $('toast').textContent='Scanning 2.4 GHz Wi-Fi...';
  try{
    const r=await fetch('/api/wifi/scan',{method:'POST'});
    const d=await r.json();
    if(!d.ok){$('toast').textContent='Scan: '+(d.reason||'busy');return;}
    const before=d.seq||0;
    for(let i=0;i<14;i++){
      await new Promise(ok=>setTimeout(ok,450));
      const gr=await fetch('/api/wifi/scan',{cache:'no-store'});
      const gd=await gr.json();
      if(!gd.scanning&&(gd.seq!==before||i>8)){
        renderAps(gd.aps);
        $('toast').textContent='Found '+(gd.aps?gd.aps.length:0)+' 2.4 GHz networks';
        return;
      }
    }
    $('toast').textContent='Scan timed out';
  }catch(e){$('toast').textContent='Scan failed';}
}
async function connectWifi(){
  const ssid=$('wSsid').value.trim(),password=$('wPass').value;
  if(!ssid){$('toast').textContent='Enter SSID first';return;}
  if(password.length>0&&password.length<8){$('toast').textContent='WPA2 password needs 8-63 chars';return;}
  $('toast').textContent='Saving to NVS & switching Wi-Fi...';
  try{
    const r=await fetch('/api/wifi/connect',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({ssid,password})});
    const d=await r.json();
    $('wPass').value='';
    $('toast').textContent=d.ok?'Saved! Switching to '+ssid+' (check Round Display for new IP)':'Error: '+(d.reason||'failed');
  }catch(e){$('toast').textContent='Saved / switching network';}
}
async function clearWifi(){
  $('toast').textContent='Clearing NVS Wi-Fi...';
  try{
    const r=await fetch('/api/wifi/clear',{method:'POST'});
    const d=await r.json();
    $('toast').textContent=d.ok?'Cleared NVS (reverted to default)':'Clear failed';
  }catch(e){$('toast').textContent='Cleared / reconnecting';}
}
async function runNetCheck(){
  $('toast').textContent='Testing Internet (DNS + TCP)...';
  try{
    const r=await fetch('/api/wifi/netcheck',{method:'POST'});
    const d=await r.json();
    $('toast').textContent='Net Check: '+(d.ok?'OK ':'FAIL ')+(d.detail||'');
    poll();
  }catch(e){$('toast').textContent='Net check failed';}
}
poll();
setInterval(poll,1000);
</script>
</body>
</html>)HTML";

bool parseActionName(const char *name, RemoteAction &out_action) {
  if (name == nullptr) {
    return false;
  }
  if (strcmp(name, "START") == 0) {
    out_action = RemoteAction::Start;
    return true;
  }
  if (strcmp(name, "PAUSE") == 0) {
    out_action = RemoteAction::Pause;
    return true;
  }
  if (strcmp(name, "RESET") == 0) {
    out_action = RemoteAction::Reset;
    return true;
  }
  if (strcmp(name, "SET_FOCUS_25") == 0) {
    out_action = RemoteAction::SetFocus25;
    return true;
  }
  if (strcmp(name, "SET_FOCUS_45") == 0) {
    out_action = RemoteAction::SetFocus45;
    return true;
  }
  if (strcmp(name, "SET_FOCUS_50") == 0) {
    out_action = RemoteAction::SetFocus50;
    return true;
  }
  if (strcmp(name, "SET_BRIGHTNESS_30") == 0) {
    out_action = RemoteAction::SetBrightness30;
    return true;
  }
  if (strcmp(name, "SET_BRIGHTNESS_60") == 0) {
    out_action = RemoteAction::SetBrightness60;
    return true;
  }
  if (strcmp(name, "SET_BRIGHTNESS_100") == 0) {
    out_action = RemoteAction::SetBrightness100;
    return true;
  }
  if (strcmp(name, "CLEAR_STATS") == 0) {
    out_action = RemoteAction::ClearStats;
    return true;
  }
  if (strcmp(name, "SHOW_MESSAGE") == 0) {
    out_action = RemoteAction::ShowMessage;
    return true;
  }
  if (strcmp(name, "SET_COMPANION") == 0) {
    out_action = RemoteAction::SetCompanion;
    return true;
  }
  return false;
}

bool sanitizeAsciiRange(const char *raw, char *out, size_t out_size, size_t max_len) {
  if (raw == nullptr || out_size < 2) {
    return false;
  }
  // Trim leading spaces.
  while (*raw == ' ') {
    ++raw;
  }
  size_t len = strlen(raw);
  while (len > 0 && raw[len - 1] == ' ') {
    --len;
  }
  if (len == 0 || len > max_len || len >= out_size) {
    return false;
  }
  for (size_t i = 0; i < len; ++i) {
    const unsigned char c = static_cast<unsigned char>(raw[i]);
    if (c < 32 || c > 126) {
      return false;
    }
    out[i] = static_cast<char>(c);
  }
  out[len] = '\0';
  return true;
}

bool sanitizeMessageText(const char *raw, char *out, size_t out_size) {
  return sanitizeAsciiRange(raw, out, out_size, REMOTE_MESSAGE_MAX_LEN);
}

// Minimal bounded JSON string field extractor for flat {"action":"...","text":"..."}.
bool extractJsonStringField(const char *json, const char *key, char *out, size_t out_size) {
  if (json == nullptr || key == nullptr || out_size == 0) {
    return false;
  }
  char needle[24];
  snprintf(needle, sizeof(needle), "\"%s\"", key);
  const char *pos = strstr(json, needle);
  if (pos == nullptr) {
    return false;
  }
  pos += strlen(needle);
  while (*pos == ' ' || *pos == '\t' || *pos == '\r' || *pos == '\n') {
    ++pos;
  }
  if (*pos != ':') {
    return false;
  }
  ++pos;
  while (*pos == ' ' || *pos == '\t' || *pos == '\r' || *pos == '\n') {
    ++pos;
  }
  if (*pos != '"') {
    return false;
  }
  ++pos;

  size_t out_idx = 0;
  while (*pos != '\0' && *pos != '"') {
    char ch = *pos++;
    if (ch == '\\') {
      if (*pos == '\0') {
        return false;
      }
      const char esc = *pos++;
      if (esc == '"' || esc == '\\' || esc == '/') {
        ch = esc;
      } else {
        return false;
      }
    }
    if (out_idx + 1 >= out_size) {
      return false;
    }
    out[out_idx++] = ch;
  }
  if (*pos != '"') {
    return false;
  }
  out[out_idx] = '\0';
  return true;
}

RemoteCommandResult dispatchCommand(
    const char *action_str,
    const char *raw_text,
    const char *source) {
  RemoteAction action;
  if (!parseActionName(action_str, action)) {
    commands_rejected++;
    Serial.printf("Remote cmd rejected (%s): unknown_action\n", source);
    return {400, false, false, "unknown_action"};
  }

  char clean_msg[REMOTE_COMPANION_PAYLOAD_MAX_LEN + 1] = "";
  if (action == RemoteAction::ShowMessage) {
    if (!sanitizeMessageText(raw_text, clean_msg, sizeof(clean_msg))) {
      commands_rejected++;
      Serial.printf("Remote cmd rejected (%s): invalid_message\n", source);
      return {400, false, false, "invalid_message"};
    }
  } else if (action == RemoteAction::SetCompanion) {
    if (!sanitizeAsciiRange(raw_text, clean_msg, sizeof(clean_msg), REMOTE_COMPANION_PAYLOAD_MAX_LEN)) {
      commands_rejected++;
      Serial.printf("Remote cmd rejected (%s): invalid_companion\n", source);
      return {400, false, false, "invalid_companion"};
    }
  }

  if (device_hooks.execute_action == nullptr) {
    commands_rejected++;
    return {503, false, false, "uninitialized"};
  }

  const RemoteCommandResult res =
      device_hooks.execute_action(action, clean_msg, millis());
  if (res.ok) {
    commands_handled++;
  } else {
    commands_rejected++;
  }
  Serial.printf("Remote cmd (%s) action=%s ok=%s applied=%s reason=%s\n",
                source,
                action_str,
                res.ok ? "true" : "false",
                res.applied ? "true" : "false",
                res.reason ? res.reason : "ok");
  return res;
}

void sendJsonCorsHeaders() {
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Access-Control-Allow-Origin", "*");
}

void handleRoot() {
  server.send_P(200, "text/html; charset=utf-8", DASHBOARD_HTML);
}

void handleStatus() {
  const WifiSnapshot &ws = wifi_snapshot();
  const WebhookStats wh = webhook_stats();
  const AiVoiceStatus aiv = ai_voice_status();
  const PomodoroConfig &cfg = config_get();
  const char *screen =
      device_hooks.ui_screen_name != nullptr ? device_hooks.ui_screen_name() : "unknown";

  char iso_time[32] = "";
  if (ws.ntp_synced) {
    snprintf(iso_time, sizeof(iso_time), "\"%sT%s+08:00\"", ws.local_date, ws.local_time);
  } else {
    snprintf(iso_time, sizeof(iso_time), "null");
  }

  char comp_state[16] = "idle";
  char comp_task[36] = "";
  bool comp_active = false;
  if (device_hooks.companion_snapshot != nullptr) {
    device_hooks.companion_snapshot(
        comp_state, sizeof(comp_state), comp_task, sizeof(comp_task), &comp_active);
  }
  // Escape double quotes or backslashes in comp_task defensively for valid JSON.
  for (size_t i = 0; comp_task[i] != '\0'; ++i) {
    if (comp_task[i] == '"' || comp_task[i] == '\\') {
      comp_task[i] = ' ';
    }
  }

  char body[1280];
  snprintf(
      body,
      sizeof(body),
      "{\"device\":\"xiao-pomodoro\",\"version\":\"%s\",\"mode\":\"%s\","
      "\"running\":%s,\"remaining\":%lu,\"elapsed_ms\":%lu,\"session_seconds\":%lu,\"done\":%lu,"
      "\"focus_minutes\":%lu,\"brightness\":%lu,\"mic\":\"%s\",\"ui_screen\":\"%s\","
      "\"wifi\":{\"connected\":%s,\"ip\":\"%s\",\"gateway\":\"%s\",\"rssi\":%ld,\"bars\":%u,"
      "\"channel\":%ld,\"cred_source\":\"%s\",\"net_detail\":\"%s\",\"ntp_synced\":%s,\"time\":%s},"
      "\"webhook\":{\"enabled\":%s,\"target\":\"%s\",\"sent\":%lu,\"fail\":%lu,\"last_http\":%ld},"
      "\"companion\":{\"active\":%s,\"state\":\"%s\",\"task\":\"%s\"},"
      "\"ai_voice\":{\"mode\":\"%s\",\"model\":\"%s\",\"target\":\"%s\",\"has_key\":%s,"
      "\"sec\":%u,\"busy\":%s,\"requests\":%lu,\"ok\":%lu,\"last_http\":%ld,\"last_reason\":\"%s\"},"
      "\"remote\":{\"handled\":%lu,\"rejected\":%lu},"
      "\"camera\":{\"streaming\":%s,\"fps_x10\":%u,\"remaining_s\":%lu,\"temp_c_x10\":%ld}}",
      APP_VERSION,
      modeLabel(),
      running ? "true" : "false",
      static_cast<unsigned long>(remaining_seconds),
      static_cast<unsigned long>(timerElapsedInSecondMs(millis())),
      static_cast<unsigned long>(sessionSeconds()),
      static_cast<unsigned long>(stats_completed_focus_count()),
      static_cast<unsigned long>(cfg.focus_minutes),
      static_cast<unsigned long>(cfg.brightness_percent),
      microphone_level_label(),
      screen,
      ws.connected ? "true" : "false",
      ws.ip,
      ws.gateway,
      static_cast<long>(ws.rssi_dbm),
      static_cast<unsigned>(ws.signal_bars),
      static_cast<long>(ws.channel),
      ws.cred_source ? ws.cred_source : "none",
      ws.net_check_detail,
      ws.ntp_synced ? "true" : "false",
      iso_time,
      wh.enabled ? "true" : "false",
      wh.masked_target,
      static_cast<unsigned long>(wh.sent_count),
      static_cast<unsigned long>(wh.fail_count),
      static_cast<long>(wh.last_http_code),
      comp_active ? "true" : "false",
      comp_state,
      comp_task,
      aiv.mode,
      aiv.model,
      aiv.masked_url,
      aiv.has_api_key ? "true" : "false",
      static_cast<unsigned>(aiv.seconds),
      aiv.phase != AiVoicePhase::Idle ? "true" : "false",
      static_cast<unsigned long>(aiv.requests),
      static_cast<unsigned long>(aiv.ok_count),
      static_cast<long>(aiv.last_http),
      aiv.last_reason,
      static_cast<unsigned long>(commands_handled),
      static_cast<unsigned long>(commands_rejected),
      stream_running ? "true" : "false",
      static_cast<unsigned>(stream_fps_x10),
      static_cast<unsigned long>(stream_remaining_s),
      static_cast<long>(stream_temp_deci_c));

  sendJsonCorsHeaders();
  server.send(200, "application/json", body);
}

void handleCommandOptions() {
  sendJsonCorsHeaders();
  server.sendHeader("Access-Control-Allow-Methods", "POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
  server.send(204);
}

void handleCommandPost() {
  char action_buf[28] = "";
  char text_buf[REMOTE_COMPANION_PAYLOAD_MAX_LEN + 8] = "";

  if (server.hasArg("action")) {
    const String a = server.arg("action");
    strncpy(action_buf, a.c_str(), sizeof(action_buf) - 1);
    if (server.hasArg("text")) {
      const String t = server.arg("text");
      strncpy(text_buf, t.c_str(), sizeof(text_buf) - 1);
    }
  } else if (server.hasArg("plain")) {
    const String plain = server.arg("plain");
    if (plain.length() == 0 || plain.length() > MAX_BODY_LEN) {
      commands_rejected++;
      sendJsonCorsHeaders();
      server.send(400, "application/json",
                  "{\"ok\":false,\"applied\":false,\"reason\":\"invalid_body\"}");
      return;
    }
    extractJsonStringField(plain.c_str(), "action", action_buf, sizeof(action_buf));
    extractJsonStringField(plain.c_str(), "text", text_buf, sizeof(text_buf));
  }

  const RemoteCommandResult res = dispatchCommand(action_buf, text_buf, "http");
  char resp[160];
  snprintf(
      resp,
      sizeof(resp),
      "{\"ok\":%s,\"applied\":%s,\"reason\":\"%s\"}",
      res.ok ? "true" : "false",
      res.applied ? "true" : "false",
      res.reason ? res.reason : "ok");
  sendJsonCorsHeaders();
  server.send(res.http_status, "application/json", resp);
}

void handleCameraSnapshot() {
  String size_arg = "VGA";
  if (server.hasArg("size")) {
    size_arg = server.arg("size");
    size_arg.toUpperCase();
  }

  CameraSnapshotResult snap =
      camera_capture_wifi_snapshot(size_arg.c_str(), pcm_capture_is_active());
  if (snap.error != nullptr || snap.jpeg_bytes == nullptr || snap.length == 0) {
    const char *reason = snap.error ? snap.error : "capture_err";
    uint16_t status = 503;
    if (strcmp(reason, "BAD_SIZE") == 0) status = 400;
    else if (strcmp(reason, "BUSY") == 0) status = 409;
    else if (strcmp(reason, "COOLDOWN") == 0) status = 429;
    camera_snapshot_free(snap);

    char resp[96];
    snprintf(resp, sizeof(resp), "{\"ok\":false,\"reason\":\"%s\"}", reason);
    sendJsonCorsHeaders();
    server.send(status, "application/json", resp);
    Serial.printf("Remote camera snapshot rejected: %s\n", reason);
    return;
  }

  char hdr[24];
  sendJsonCorsHeaders();
  server.sendHeader(
      "Access-Control-Expose-Headers",
      "X-Camera-Width, X-Camera-Height, X-Camera-Capture-Ms, X-Camera-Temp-C, X-Camera-Size-Bytes");
  snprintf(hdr, sizeof(hdr), "%lu", static_cast<unsigned long>(snap.width));
  server.sendHeader("X-Camera-Width", hdr);
  snprintf(hdr, sizeof(hdr), "%lu", static_cast<unsigned long>(snap.height));
  server.sendHeader("X-Camera-Height", hdr);
  snprintf(hdr, sizeof(hdr), "%lu", static_cast<unsigned long>(snap.capture_ms));
  server.sendHeader("X-Camera-Capture-Ms", hdr);
  snprintf(hdr, sizeof(hdr), "%lu", static_cast<unsigned long>(snap.length));
  server.sendHeader("X-Camera-Size-Bytes", hdr);
  if (snap.temp_deci_c > -500) {
    snprintf(hdr, sizeof(hdr), "%ld.%ld",
             static_cast<long>(snap.temp_deci_c / 10),
             static_cast<long>(abs(snap.temp_deci_c % 10)));
    server.sendHeader("X-Camera-Temp-C", hdr);
  }

  server.setContentLength(snap.length);
  server.send(200, "image/jpeg", "");
  WiFiClient client = server.client();
  size_t sent = 0;
  while (sent < snap.length && client.connected()) {
    const size_t chunk = (snap.length - sent > 2048U) ? 2048U : (snap.length - sent);
    const size_t written = client.write(snap.jpeg_bytes + sent, chunk);
    if (written == 0) {
      break;
    }
    sent += written;
    yield();
  }

  camera_snapshots_served++;
  Serial.printf("Remote camera snapshot sent: %lux%lu len=%lu/%lu ms=%lu\n",
                static_cast<unsigned long>(snap.width),
                static_cast<unsigned long>(snap.height),
                static_cast<unsigned long>(sent),
                static_cast<unsigned long>(snap.length),
                static_cast<unsigned long>(snap.capture_ms));
  camera_snapshot_free(snap);
}

void handleCameraStreamStop() {
  stream_stop_requested = true;
  sendJsonCorsHeaders();
  server.send(200, "application/json", "{\"ok\":true,\"stopping\":true}");
}

void handleAudioRecord() {
  uint32_t sec = 4U;
  if (server.hasArg("sec")) {
    const String s = server.arg("sec");
    const long v = s.toInt();
    if (v < 1L || v > 5L) {
      sendJsonCorsHeaders();
      server.send(400, "application/json", "{\"ok\":false,\"reason\":\"BAD_DURATION\"}");
      return;
    }
    sec = static_cast<uint32_t>(v);
  }

  const bool camera_busy =
      camera_capture_is_active() ||
      camera_wifi_stream_is_active() ||
      camera_display_state() != CameraDisplayState::Off;
  const bool mic_ok = microphone_read_level().ok;

  if (!camera_busy && mic_ok && !pcm_capture_is_active() && device_hooks.execute_action != nullptr) {
    char payload[32];
    snprintf(payload, sizeof(payload), "thinking|Listening %lus...", static_cast<unsigned long>(sec));
    device_hooks.execute_action(RemoteAction::SetCompanion, payload, millis());
  }

  WifiAudioResult rec = pcm_capture_wifi_wav(sec, mic_ok, camera_busy);
  if (rec.error != nullptr || rec.wav_bytes == nullptr || rec.length == 0) {
    const char *reason = rec.error ? rec.error : "capture_err";
    uint16_t status = 503;
    if (strcmp(reason, "BAD_DURATION") == 0) status = 400;
    else if (strcmp(reason, "BUSY") == 0) status = 409;
    pcm_capture_wifi_free(rec);

    char resp[96];
    snprintf(resp, sizeof(resp), "{\"ok\":false,\"reason\":\"%s\"}", reason);
    sendJsonCorsHeaders();
    server.send(status, "application/json", resp);
    Serial.printf("Remote audio record rejected: %s\n", reason);
    return;
  }

  char hdr[24];
  sendJsonCorsHeaders();
  server.sendHeader(
      "Access-Control-Expose-Headers",
      "X-Audio-Sample-Rate, X-Audio-Duration-Ms, X-Audio-Peak, X-Audio-Raw-Peak, X-Audio-Size-Bytes");
  snprintf(hdr, sizeof(hdr), "%lu", static_cast<unsigned long>(rec.sample_rate));
  server.sendHeader("X-Audio-Sample-Rate", hdr);
  snprintf(hdr, sizeof(hdr), "%lu", static_cast<unsigned long>(rec.duration_ms));
  server.sendHeader("X-Audio-Duration-Ms", hdr);
  snprintf(hdr, sizeof(hdr), "%lu", static_cast<unsigned long>(rec.peak_abs));
  server.sendHeader("X-Audio-Peak", hdr);
  snprintf(hdr, sizeof(hdr), "%lu", static_cast<unsigned long>(rec.raw_peak));
  server.sendHeader("X-Audio-Raw-Peak", hdr);
  snprintf(hdr, sizeof(hdr), "%lu", static_cast<unsigned long>(rec.length));
  server.sendHeader("X-Audio-Size-Bytes", hdr);

  server.setContentLength(rec.length);
  server.send(200, "audio/wav", "");
  WiFiClient client = server.client();
  size_t sent = 0;
  while (sent < rec.length && client.connected()) {
    const size_t chunk = (rec.length - sent > 2048U) ? 2048U : (rec.length - sent);
    const size_t written = client.write(rec.wav_bytes + sent, chunk);
    if (written == 0) {
      break;
    }
    sent += written;
    yield();
  }

  Serial.printf("Remote audio WAV sent: sec=%lu bytes=%lu/%lu raw_peak=%lu peak=%lu\n",
                static_cast<unsigned long>(sec),
                static_cast<unsigned long>(sent),
                static_cast<unsigned long>(rec.length),
                static_cast<unsigned long>(rec.raw_peak),
                static_cast<unsigned long>(rec.peak_abs));
  pcm_capture_wifi_free(rec);
}

void handleWifiScanPost() {
  const uint32_t seq = wifi_snapshot().scan_seq;
  const bool started = wifi_start_scan();
  char resp[96];
  snprintf(resp, sizeof(resp), "{\"ok\":%s,\"seq\":%lu,\"reason\":\"%s\"}",
           started ? "true" : "false",
           static_cast<unsigned long>(seq),
           started ? "started" : "scan_busy");
  sendJsonCorsHeaders();
  server.send(started ? 200 : 409, "application/json", resp);
}

void handleWifiScanGet() {
  const WifiSnapshot &ws = wifi_snapshot();
  char scan_json[384];
  wifi_format_scan_json(scan_json, sizeof(scan_json));
  char resp[448];
  // Wrap scan_json's seq & aps with scanning flag cleanly.
  const char *aps_pos = strstr(scan_json, "\"aps\":");
  snprintf(resp, sizeof(resp), "{\"scanning\":%s,\"seq\":%lu,%s",
           ws.scan_in_progress ? "true" : "false",
           static_cast<unsigned long>(ws.scan_seq),
           aps_pos ? aps_pos : "\"aps\":[]}");
  sendJsonCorsHeaders();
  server.send(200, "application/json", resp);
}

void handleWifiConnectPost() {
  char ssid[36] = "";
  char pass[68] = "";
  if (server.hasArg("plain")) {
    const String plain = server.arg("plain");
    if (plain.length() > 0 && plain.length() <= MAX_BODY_LEN) {
      extractJsonStringField(plain.c_str(), "ssid", ssid, sizeof(ssid));
      extractJsonStringField(plain.c_str(), "password", pass, sizeof(pass));
    }
  }
  const size_t slen = strlen(ssid);
  const size_t plen = strlen(pass);
  if (slen == 0 || slen > 32) {
    memset(pass, 0, sizeof(pass));
    sendJsonCorsHeaders();
    server.send(400, "application/json", "{\"ok\":false,\"reason\":\"invalid_ssid\"}");
    return;
  }
  if (plen > 0 && (plen < 8 || plen > 63)) {
    memset(pass, 0, sizeof(pass));
    sendJsonCorsHeaders();
    server.send(400, "application/json", "{\"ok\":false,\"reason\":\"invalid_password\"}");
    return;
  }
  sendJsonCorsHeaders();
  server.send(200, "application/json", "{\"ok\":true,\"reason\":\"connecting\"}");
  delay(60);
  wifi_set_credentials(ssid, pass, nullptr, 0);
  memset(pass, 0, sizeof(pass));
}

void handleWifiClearPost() {
  sendJsonCorsHeaders();
  server.send(200, "application/json", "{\"ok\":true,\"reason\":\"cleared\"}");
  wifi_clear_saved_credentials();
}

void handleWifiNetCheckPost() {
  const bool ok = wifi_run_netcheck(nullptr);
  const WifiSnapshot &ws = wifi_snapshot();
  char resp[96];
  snprintf(resp, sizeof(resp), "{\"ok\":%s,\"detail\":\"%s\"}",
           ok ? "true" : "false", ws.net_check_detail);
  sendJsonCorsHeaders();
  server.send(200, "application/json", resp);
}

void handleWebhookSetPost() {
  char url[148] = "";
  if (server.hasArg("plain")) {
    const String plain = server.arg("plain");
    if (plain.length() > 0 && plain.length() <= MAX_BODY_LEN) {
      extractJsonStringField(plain.c_str(), "url", url, sizeof(url));
    }
  }
  if (!webhook_set_url(url)) {
    sendJsonCorsHeaders();
    server.send(400, "application/json", "{\"ok\":false,\"reason\":\"invalid_url\"}");
    return;
  }
  const WebhookStats wh = webhook_stats();
  char resp[160];
  snprintf(resp, sizeof(resp), "{\"ok\":true,\"enabled\":%s,\"target\":\"%s\"}",
           wh.enabled ? "true" : "false", wh.masked_target);
  sendJsonCorsHeaders();
  server.send(200, "application/json", resp);
}

void handleWebhookClearPost() {
  webhook_clear_url();
  const WebhookStats wh = webhook_stats();
  char resp[160];
  snprintf(resp, sizeof(resp), "{\"ok\":true,\"enabled\":%s,\"target\":\"%s\"}",
           wh.enabled ? "true" : "false", wh.masked_target);
  sendJsonCorsHeaders();
  server.send(200, "application/json", resp);
}

void handleWebhookTestPost() {
  const bool queued = webhook_send_test();
  sendJsonCorsHeaders();
  if (!queued) {
    server.send(400, "application/json", "{\"ok\":false,\"reason\":\"webhook_disabled_or_full\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true,\"queued\":true}");
}

void handleAiVoiceConfigPost() {
  char mode[16] = "";
  char url[164] = "";
  char key[100] = "";
  char model[52] = "";
  char sec_str[8] = "";
  bool has_mode = false, has_url = false, has_key = false, has_model = false;
  int sec = 0;

  if (server.hasArg("plain")) {
    const String plain = server.arg("plain");
    if (plain.length() > 0 && plain.length() <= 512) {
      has_mode = extractJsonStringField(plain.c_str(), "mode", mode, sizeof(mode));
      has_url = extractJsonStringField(plain.c_str(), "url", url, sizeof(url));
      has_key = extractJsonStringField(plain.c_str(), "api_key", key, sizeof(key));
      has_model = extractJsonStringField(plain.c_str(), "model", model, sizeof(model));
      if (extractJsonStringField(plain.c_str(), "seconds", sec_str, sizeof(sec_str))) {
        sec = atoi(sec_str);
      }
    }
  }
  const bool ok = ai_voice_configure(
      has_mode ? mode : nullptr,
      has_url ? url : nullptr,
      has_key ? key : nullptr,
      has_model ? model : nullptr,
      sec);
  memset(key, 0, sizeof(key));
  const AiVoiceStatus st = ai_voice_status();
  char resp[256];
  snprintf(resp, sizeof(resp),
           "{\"ok\":%s,\"mode\":\"%s\",\"model\":\"%s\",\"target\":\"%s\",\"has_key\":%s,\"sec\":%u}",
           ok ? "true" : "false",
           st.mode, st.model, st.masked_url,
           st.has_api_key ? "true" : "false",
           static_cast<unsigned>(st.seconds));
  sendJsonCorsHeaders();
  server.send(ok ? 200 : 400, "application/json", resp);
}

void handleAiVoiceTriggerPost() {
  uint8_t sec = 0;
  if (server.hasArg("sec")) {
    const long v = server.arg("sec").toInt();
    if (v >= 1 && v <= 5) sec = static_cast<uint8_t>(v);
  }
  const bool started = ai_voice_trigger(sec);
  sendJsonCorsHeaders();
  if (!started) {
    server.send(409, "application/json", "{\"ok\":false,\"reason\":\"busy_or_offline\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true,\"started\":true}");
}

bool writeClientAll(WiFiClient &client, const uint8_t *data, size_t len) {
  size_t sent = 0;
  while (sent < len && client.connected() && !stream_stop_requested) {
    const size_t chunk = (len - sent > 2048U) ? 2048U : (len - sent);
    const size_t n = client.write(data + sent, chunk);
    if (n == 0) {
      return false;
    }
    sent += n;
    vTaskDelay(1);
  }
  return sent == len;
}

void serveStreamClient(WiFiClient &client) {
  client.setTimeout(1000);
  client.setNoDelay(true);

  // Read HTTP request line.
  char req_line[96] = "";
  size_t pos = 0;
  const unsigned long hdr_deadline = millis() + 600;
  while (millis() < hdr_deadline && client.connected()) {
    if (client.available()) {
      const int c = client.read();
      if (c == '\n') break;
      if (c != '\r' && pos + 1 < sizeof(req_line)) {
        req_line[pos++] = static_cast<char>(c);
      }
    } else {
      vTaskDelay(pdMS_TO_TICKS(5));
    }
  }
  req_line[pos] = '\0';

  // Drain remaining request headers quickly.
  while (client.available()) {
    client.read();
  }

  if (strncmp(req_line, "GET /stream", 11) != 0) {
    client.print("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    client.stop();
    return;
  }

  const char *size_arg = (strstr(req_line, "size=VGA") != nullptr) ? "VGA" : "QVGA";
  const char *err = camera_wifi_stream_start(size_arg, pcm_capture_is_active());
  if (err != nullptr) {
    char resp[160];
    const uint16_t code = strcmp(err, "BUSY") == 0 ? 409 : 503;
    snprintf(resp, sizeof(resp),
             "HTTP/1.1 %u Error\r\nContent-Type: application/json\r\n"
             "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n"
             "{\"ok\":false,\"reason\":\"%s\"}",
             static_cast<unsigned>(code), err);
    client.print(resp);
    client.stop();
    Serial.printf("Remote camera stream rejected: %s\n", err);
    return;
  }

  uint8_t *frame_buf = static_cast<uint8_t *>(
      heap_caps_malloc(STREAM_BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!frame_buf) {
    camera_wifi_stream_stop();
    client.print("HTTP/1.1 503 Out of Memory\r\nConnection: close\r\n\r\n");
    client.stop();
    return;
  }

  stream_stop_requested = false;
  stream_running = true;
  stream_fps_x10 = 0;
  stream_remaining_s = STREAM_MAX_MS / 1000UL;
  stream_temp_deci_c = camera_display_temp_deci_c();

  client.print(
      "HTTP/1.1 200 OK\r\n"
      "Content-Type: multipart/x-mixed-replace; boundary=xiaoframe\r\n"
      "Cache-Control: no-store\r\n"
      "Access-Control-Allow-Origin: *\r\n"
      "Connection: close\r\n\r\n");

  const unsigned long started_ms = millis();
  unsigned long fps_window_ms = started_ms;
  unsigned long last_temp_ms = started_ms;
  uint16_t fps_frames = 0;
  uint32_t total_frames = 0;
  const char *stop_reason = "client_closed";

  Serial.printf("Remote camera stream started (%s)\n", size_arg);

  while (client.connected()) {
    if (stream_stop_requested) {
      stop_reason = "stop_api";
      break;
    }
    const unsigned long now = millis();
    const unsigned long elapsed = now - started_ms;
    if (elapsed >= STREAM_MAX_MS) {
      stop_reason = "timeout_60s";
      break;
    }
    stream_remaining_s = (STREAM_MAX_MS - elapsed + 999UL) / 1000UL;

    if (now - last_temp_ms >= 2000) {
      last_temp_ms = now;
      const int32_t t = camera_display_temp_deci_c();
      stream_temp_deci_c = t;
      if (t >= STREAM_MAX_TEMP_DECI_C) {
        stop_reason = "thermal_limit";
        break;
      }
    }

    size_t jpeg_len = 0;
    if (!camera_wifi_stream_grab_copy(frame_buf, STREAM_BUF_BYTES, jpeg_len)) {
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }

    char part_hdr[96];
    const int hdr_len = snprintf(
        part_hdr,
        sizeof(part_hdr),
        "--xiaoframe\r\nContent-Type: image/jpeg\r\nContent-Length: %lu\r\n\r\n",
        static_cast<unsigned long>(jpeg_len));
    if (hdr_len <= 0 ||
        !writeClientAll(client, reinterpret_cast<const uint8_t *>(part_hdr), static_cast<size_t>(hdr_len)) ||
        !writeClientAll(client, frame_buf, jpeg_len) ||
        !writeClientAll(client, reinterpret_cast<const uint8_t *>("\r\n"), 2)) {
      stop_reason = stream_stop_requested ? "stop_api" : "write_closed";
      break;
    }

    total_frames++;
    fps_frames++;
    const unsigned long fps_dt = millis() - fps_window_ms;
    if (fps_dt >= 500) {
      stream_fps_x10 = static_cast<uint16_t>((static_cast<uint32_t>(fps_frames) * 10000UL) / fps_dt);
      fps_frames = 0;
      fps_window_ms = millis();
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }

  heap_caps_free(frame_buf);
  camera_wifi_stream_stop();
  client.stop();
  stream_running = false;
  stream_stop_requested = false;
  stream_fps_x10 = 0;
  stream_remaining_s = 0;
  Serial.printf("Remote camera stream stopped reason=%s frames=%lu\n",
                stop_reason, static_cast<unsigned long>(total_frames));
}

void cameraStreamServerTask(void *param) {
  (void)param;
  for (;;) {
    if (stream_server_started && wifi_snapshot().connected) {
      WiFiClient client = stream_server.available();
      if (client) {
        serveStreamClient(client);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(25));
  }
}

void handleNotFound() {
  sendJsonCorsHeaders();
  server.send(404, "application/json", "{\"ok\":false,\"reason\":\"not_found\"}");
}

void startServerIfNeeded() {
  if (!server_started) {
    server.on("/", HTTP_GET, handleRoot);
    server.on("/api/status", HTTP_GET, handleStatus);
    server.on("/api/command", HTTP_OPTIONS, handleCommandOptions);
    server.on("/api/command", HTTP_POST, handleCommandPost);
    server.on("/api/camera/snapshot", HTTP_GET, handleCameraSnapshot);
    server.on("/api/camera/stream/stop", HTTP_POST, handleCameraStreamStop);
    server.on("/api/audio/record", HTTP_GET, handleAudioRecord);
    server.on("/api/wifi/scan", HTTP_POST, handleWifiScanPost);
    server.on("/api/wifi/scan", HTTP_GET, handleWifiScanGet);
    server.on("/api/wifi/connect", HTTP_POST, handleWifiConnectPost);
    server.on("/api/wifi/clear", HTTP_POST, handleWifiClearPost);
    server.on("/api/wifi/netcheck", HTTP_POST, handleWifiNetCheckPost);
    server.on("/api/webhook/set", HTTP_POST, handleWebhookSetPost);
    server.on("/api/webhook/clear", HTTP_POST, handleWebhookClearPost);
    server.on("/api/webhook/test", HTTP_POST, handleWebhookTestPost);
    server.on("/api/ai-voice/config", HTTP_POST, handleAiVoiceConfigPost);
    server.on("/api/ai-voice/trigger", HTTP_POST, handleAiVoiceTriggerPost);
    server.onNotFound(handleNotFound);
    server.begin();
    server_started = true;
    Serial.printf("Remote HTTP server ready http://%s/\n", wifi_snapshot().ip);
  }
  if (!stream_server_started) {
    stream_server.begin();
    stream_server.setNoDelay(true);
    stream_server_started = true;
    xTaskCreatePinnedToCore(
        cameraStreamServerTask,
        "cam_mjpeg_srv",
        6144,
        nullptr,
        tskIDLE_PRIORITY + 1,
        nullptr,
        0);
    Serial.printf("Remote camera stream ready http://%s:%u/stream\n",
                  wifi_snapshot().ip, static_cast<unsigned>(STREAM_PORT));
  }
  if (!mdns_started) {
    if (MDNS.begin(MDNS_HOSTNAME)) {
      MDNS.addService("http", "tcp", HTTP_PORT);
      mdns_started = true;
      Serial.printf("Remote mDNS ready http://%s.local/\n", MDNS_HOSTNAME);
    }
  }
}
}  // namespace

void remote_control_begin(const RemoteDeviceHooks &hooks) {
  device_hooks = hooks;
}

void remote_control_update(unsigned long now, bool allow_http) {
  (void)now;
  if (!wifi_snapshot().connected) {
    return;
  }
  startServerIfNeeded();
  if (allow_http && server_started) {
    server.handleClient();
  }
}

RemoteCommandResult remote_control_dispatch_text(const char *cmd_line, const char *source) {
  if (cmd_line == nullptr || cmd_line[0] == '\0') {
    commands_rejected++;
    return {400, false, false, "empty_command"};
  }
  char action_buf[28] = "";
  const char *space = strchr(cmd_line, ' ');
  const char *msg_arg = "";
  if (space != nullptr) {
    const size_t alen = static_cast<size_t>(space - cmd_line);
    if (alen == 0 || alen >= sizeof(action_buf)) {
      commands_rejected++;
      return {400, false, false, "unknown_action"};
    }
    memcpy(action_buf, cmd_line, alen);
    action_buf[alen] = '\0';
    msg_arg = space + 1;
  } else {
    strncpy(action_buf, cmd_line, sizeof(action_buf) - 1);
  }
  return dispatchCommand(action_buf, msg_arg, source ? source : "unknown");
}

const char *remote_control_ui_screen_name() {
  return device_hooks.ui_screen_name != nullptr ? device_hooks.ui_screen_name() : "unknown";
}

bool remote_control_handle_command(const char *line) {
  if (line == nullptr) {
    return false;
  }
  if (strncmp(line, "REMOTE", 6) != 0 || (line[6] != '\0' && line[6] != ' ')) {
    return false;
  }

  if (strcmp(line, "REMOTE STATUS") == 0) {
    const WifiSnapshot &ws = wifi_snapshot();
    Serial.printf(
        "REMOTE STATUS http=%s port=%u mdns=%s ip=%s handled=%lu rejected=%lu\n",
        server_started ? "up" : "down",
        static_cast<unsigned>(HTTP_PORT),
        mdns_started ? "xiao-pomodoro.local" : "off",
        ws.ip,
        static_cast<unsigned long>(commands_handled),
        static_cast<unsigned long>(commands_rejected));
    return true;
  }

  if (strncmp(line, "REMOTE CMD ", 11) == 0) {
    const RemoteCommandResult res = remote_control_dispatch_text(line + 11, "serial");
    Serial.printf("REMOTE RESULT http=%u ok=%s applied=%s reason=%s\n",
                  static_cast<unsigned>(res.http_status),
                  res.ok ? "true" : "false",
                  res.applied ? "true" : "false",
                  res.reason ? res.reason : "ok");
    return true;
  }

  if (strcmp(line, "REMOTE CAMTEST") == 0 || strncmp(line, "REMOTE CAMTEST ", 15) == 0) {
    const char *size_arg = (line[14] == ' ') ? (line + 15) : "VGA";
    CameraSnapshotResult snap =
        camera_capture_wifi_snapshot(size_arg, pcm_capture_is_active());
    if (snap.error != nullptr) {
      Serial.printf("REMOTE CAMTEST ERR reason=%s\n", snap.error);
    } else {
      Serial.printf("REMOTE CAMTEST OK size=%lux%lu bytes=%lu ms=%lu temp_deci_c=%ld\n",
                    static_cast<unsigned long>(snap.width),
                    static_cast<unsigned long>(snap.height),
                    static_cast<unsigned long>(snap.length),
                    static_cast<unsigned long>(snap.capture_ms),
                    static_cast<long>(snap.temp_deci_c));
    }
    camera_snapshot_free(snap);
    return true;
  }

  Serial.println("REMOTE ERR BAD_CMD");
  return true;
}

void remote_control_reject_command() {
  Serial.println("REMOTE ERR BAD_CMD");
}

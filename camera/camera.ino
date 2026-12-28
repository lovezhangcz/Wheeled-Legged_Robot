// AI Thinker ESP32-CAM. GPIO0 drives XCLK and must never be polled as a BOOT key.
#include "esp_camera.h"
#include "ota_common.h"
#include "ble_ota.h"

#ifndef OTA_CAMERA
#error "Build this sketch with tools/build_ota.py camera_app"
#endif

static WebServer server(OTA_HTTP_PORT);
static RobotNetConfig network;
static bool cameraReady;
static bool online;
static bool saved;
static uint32_t lastConnect;
static uint32_t enterAt;
static char imageSha[65];

static bool startCamera() {
  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_0;
  c.ledc_timer = LEDC_TIMER_0;
  c.pin_pwdn = 32;
  c.pin_reset = -1;
  c.pin_xclk = 0;
  c.pin_sccb_sda = 26;
  c.pin_sccb_scl = 27;
  c.pin_d0 = 5;
  c.pin_d1 = 18;
  c.pin_d2 = 19;
  c.pin_d3 = 21;
  c.pin_d4 = 36;
  c.pin_d5 = 39;
  c.pin_d6 = 34;
  c.pin_d7 = 35;
  c.pin_vsync = 25;
  c.pin_href = 23;
  c.pin_pclk = 22;
  c.xclk_freq_hz = 20000000;
  c.pixel_format = PIXFORMAT_JPEG;
  c.frame_size = psramFound() ? FRAMESIZE_SVGA : FRAMESIZE_QVGA;
  c.jpeg_quality = psramFound() ? 12 : 14;
  c.fb_location = psramFound() ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM;
  c.fb_count = 1;
  esp_err_t err = esp_camera_init(&c);
  if (err != ESP_OK) {
    Serial.printf("[CAM] init failed: %s\n", esp_err_to_name(err));
    return false;
  }
  sensor_t *sensor = esp_camera_sensor_get();
  sensor->set_vflip(sensor, 1);
  Serial.printf("[CAM] sensor=%04x PSRAM=%u\n", sensor->id.PID, ESP.getPsramSize());
  return true;
}

static String statusJson() {
  String json = "{" OTA_ID_JSON "\"role\":\"app\",\"ota_proto\":2,\"flash_mode\":\"dio\",";
  json += "\"build\":\"" __DATE__ " " __TIME__ "\",";
  json += "\"sha256\":\"" + String(imageSha) + "\",";
  json += "\"running\":\"" + otaCurrentPartition() + "\",";
  json += "\"next_boot\":\"" + otaBootPartition() + "\",";
  json += "\"prev_slot\":\"" + otaPrevSlot() + "\",";
  json += "\"ip\":\"" + WiFi.localIP().toString() + "\",";
  json += "\"mdns\":\"" + String(network.mdnsName) + ".local\",";
  json += "\"camera_ready\":" + String(cameraReady ? "true" : "false") + ",";
  json += "\"psram\":" + String(ESP.getPsramSize()) + ",";
  json += "\"heap\":" + String(ESP.getFreeHeap()) + ",";
  json += "\"uptime_ms\":" + String(millis()) + "}";
  return json;
}

static const char *requestBoot() {
  // 留出分片回包的时间，0 保留为未触发状态。
  if (!enterAt) enterAt = (millis() + 1500) | 1U;
  return "{\"ok\":true,\"action\":\"enter_boot\",\"reboot\":true}";
}

static bool cameraCommand(const char *json, char *reply, size_t cap) {
  char cmd[32];
  if (!bleJsonString(json, "cmd", cmd, sizeof(cmd))) return false;
  if (!strcmp(cmd, "status")) strlcpy(reply, statusJson().c_str(), cap);
  else if (!strcmp(cmd, "ota_enter")) strlcpy(reply, requestBoot(), cap);
  else return false;
  return true;
}

static const BleOtaHandlers handlers = {
  "app", cameraCommand, nullptr, nullptr, nullptr, nullptr, nullptr
};

static void capture() {
  if (!otaCheckAuth(server, network)) return;
  camera_fb_t *frame = cameraReady && !enterAt ? esp_camera_fb_get() : nullptr;
  if (!frame) {
    server.send(503, "text/plain", "Camera unavailable");
    return;
  }
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(frame->len);
  server.send(200, "image/jpeg", "");
  server.sendContent(reinterpret_cast<const char *>(frame->buf), frame->len);
  esp_camera_fb_return(frame);
}

static void setupWeb() {
  server.on("/api/status", HTTP_GET, []() { server.send(200, "application/json", statusJson()); });
  server.on("/api/ota/enter", HTTP_POST, []() {
    if (otaCheckAuth(server, network)) server.send(200, "application/json", requestBoot());
  });
  server.on("/capture.jpg", HTTP_GET, capture);
  server.on("/", HTTP_GET, []() {
    if (!otaCheckAuth(server, network)) return;
    server.send(200, "text/html; charset=utf-8", R"HTML(<!doctype html>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>WheelCam</title><style>body{background:#121923;color:#ecf4fa;font:16px system-ui;max-width:800px;margin:5vh auto;padding:16px}img{width:100%;display:block;margin:20px 0}button{padding:10px 15px}</style>
<h2>WheelCam · ESP32-CAM</h2><img id="frame" alt="摄像头暂不可用">
<button onclick="location.reload()">重新预览</button>
<button onclick="upgrade()">进入 BOOT 升级</button>
<script>
let live=true;const pic=document.getElementById('frame');
function refresh(){if(live)pic.src='/capture.jpg?t='+Date.now()}
pic.onload=()=>setTimeout(refresh,200);refresh();
async function upgrade(){if(!confirm('停止预览并进入摄像头升级页面？'))return;
live=false;const r=await fetch('/api/ota/enter',{method:'POST'});
if(r.ok)setTimeout(()=>location.reload(),8000);else alert('进入 BOOT 失败')}
</script>)HTML");
  });
}

void setup() {
  Serial.begin(115200);
  pinMode(4, OUTPUT);
  digitalWrite(4, LOW);
  uint8_t digest[32];
  if (esp_partition_get_sha256(esp_ota_get_running_partition(), digest) == ESP_OK) {
    for (size_t i = 0; i < sizeof(digest); ++i) snprintf(imageSha + 2*i, 3, "%02x", digest[i]);
  }
  saved = otaNetLoad(network);
  bleOtaStart(&handlers, OTA_BLE_NAME);
  setupWeb();
  if (saved) {
    WiFi.persistent(false);
    WiFi.setHostname(network.mdnsName);
    WiFi.mode(WIFI_STA);
    if (network.useStaticIP) WiFi.config(network.localIP, network.gateway, network.subnet, network.dns);
    WiFi.begin(network.ssid, network.password);
    lastConnect = millis();
  }
  cameraReady = startCamera();
  Serial.printf("[CAM] %s heap=%u\n", otaBuildInfo("app").c_str(), ESP.getFreeHeap());
}

void loop() {
  bleOtaPoll();
  if (enterAt) {
    if ((int32_t)(millis() - enterAt) >= 0) {
      if (!otaEnterFactory()) Serial.println("[CAM] Cannot select BOOT");
      esp_restart();
    }
  } else if (saved) {
    const bool connected = WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0,0,0,0);
    if (connected && !online) {
      server.begin();
      if (MDNS.begin(network.mdnsName)) MDNS.addService("http", "tcp", OTA_HTTP_PORT);
      Serial.printf("[CAM] http://%s:%d/\n", WiFi.localIP().toString().c_str(), OTA_HTTP_PORT);
    } else if (!connected && online) {
      MDNS.end();
      server.stop();
    }
    online = connected;
    if (online) server.handleClient();
    else if (millis() - lastConnect >= 30000) {
      lastConnect = millis();
      WiFi.reconnect();
    }
  }
  delay(1);
}

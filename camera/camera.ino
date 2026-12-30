// AI Thinker ESP32-CAM. GPIO0 drives XCLK and must never be polled as a BOOT key.
#include "esp_camera.h"
#include "ota_common.h"
#include "ble_ota.h"
#include "preview.h"
#include "audio_io.h"
#include <sys/socket.h>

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
static int frameWidth;
static int jpegQuality;
static NetworkClient viewer;
static camera_fb_t *pending;
static size_t sent;
static uint32_t lastWrite;
static char part[96];
static size_t partSize;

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
  c.fb_count = psramFound() ? 2 : 1;
  c.grab_mode = psramFound() ? CAMERA_GRAB_LATEST : CAMERA_GRAB_WHEN_EMPTY;
  esp_err_t err = esp_camera_init(&c);
  if (err != ESP_OK) {
    Serial.printf("[CAM] init failed: %s\n", esp_err_to_name(err));
    return false;
  }
  sensor_t *sensor = esp_camera_sensor_get();
  sensor->set_vflip(sensor, 1);
  frameWidth = psramFound() ? 800 : 320;
  jpegQuality = c.jpeg_quality;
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
  json += "\"width\":" + String(frameWidth) + ",\"quality\":" + String(jpegQuality) + ",";
  json += "\"streaming\":" + String(viewer.fd() >= 0 ? "true" : "false") + ",";
  json += "\"audio\":" + AudioIO::status() + ",";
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

static void stopStream() {
  viewer.stop();
  if (pending) esp_camera_fb_return(pending);
  pending = nullptr;
}

// 切到小图时，驱动可能把缓冲区内上一张大图的 EOI 当成结束位置。
// 跳过有长度的 JPEG 头段，只发送本帧扫描数据到第一个 EOI，避免夹带旧画面。
static size_t jpegLength(const uint8_t *buf, size_t len) {
  if (len < 4 || buf[0] != 0xff || buf[1] != 0xd8) return 0;
  size_t pos = 2;
  while (pos + 4 <= len && buf[pos] == 0xff) {
    uint8_t marker = buf[pos + 1];
    size_t segment = (buf[pos + 2] << 8) | buf[pos + 3];
    if (segment < 2 || segment > len - pos - 2) return 0;
    pos += 2 + segment;
    if (marker != 0xda) continue;
    for (; pos + 1 < len; ++pos) {
      if (buf[pos] == 0xff && buf[pos + 1] == 0xd9) return pos + 2;
    }
    break;
  }
  return 0;
}

static camera_fb_t *getJpeg() {
  camera_fb_t *frame = esp_camera_fb_get();
  if (!frame) return nullptr;
  frame->len = jpegLength(frame->buf, frame->len);
  if (frame->len) return frame;
  esp_camera_fb_return(frame);
  return nullptr;
}

// 仅在主循环切换传感器，丢掉切换前已经排队或正在采集的帧。
static bool prepareCamera() {
  if (!otaCheckAuth(server, network)) return false;
  if (!cameraReady || enterAt) {
    server.send(503, "text/plain", "Camera unavailable");
    return false;
  }
  String width = server.hasArg("width") ? server.arg("width") : String(frameWidth);
  framesize_t size;
  if (width == "160") size = FRAMESIZE_QQVGA;
  else if (width == "320") size = FRAMESIZE_QVGA;
  else if (width == "640" && psramFound()) size = FRAMESIZE_VGA;
  else if (width == "800" && psramFound()) size = FRAMESIZE_SVGA;
  else {
    server.send(400, "text/plain", "Unsupported width");
    return false;
  }
  int quality = jpegQuality;
  if (server.hasArg("quality")) {
    String q = server.arg("quality");
    if (q != "12" && q != "22" && q != "34") {
      server.send(400, "text/plain", "Unsupported quality");
      return false;
    }
    quality = q.toInt();
  }
  if (viewer.fd() >= 0) {
    if (viewer.connected()) {
      server.send(409, "text/plain", "Stream in use");
      return false;
    }
    stopStream();
  }
  int pixels = width.toInt();
  if (pixels == frameWidth && quality == jpegQuality) return true;
  sensor_t *sensor = esp_camera_sensor_get();
  if (pixels != frameWidth && sensor->set_framesize(sensor, size) != 0) {
    server.send(503, "text/plain", "Cannot change resolution");
    return false;
  }
  frameWidth = pixels;
  if (sensor->set_quality(sensor, quality) != 0) {
    server.send(503, "text/plain", "Cannot change quality");
    return false;
  }
  jpegQuality = quality;
  for (int i = 0; i < 2; ++i) {
    camera_fb_t *old = esp_camera_fb_get();
    if (!old) break;
    esp_camera_fb_return(old);
  }
  return true;
}

static void capture() {
  if (!prepareCamera()) return;
  camera_fb_t *frame = getJpeg();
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

static void startStream() {
  if (!prepareCamera()) return;
  // WebServer 释放本次请求后保留同一个 socket，8081 仍可处理状态和升级。
  viewer = server.client();
  viewer.setNoDelay(true);
  static const char headers[] =
    "HTTP/1.1 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=wheelcam\r\n"
    "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
  if (viewer.print(headers) != sizeof(headers) - 1) stopStream();
  lastWrite = millis();
}

// 每轮只做一次非阻塞发送，慢客户端不会占住 HTTP、BLE 或 OTA。
static void pumpStream() {
  if (viewer.fd() < 0) return;
  if (!viewer.connected() || millis() - lastWrite > 4000) {
    stopStream();
    return;
  }
  if (!pending) {
    pending = getJpeg();
    if (!pending) { stopStream(); return; }
    partSize = snprintf(part, sizeof(part),
      "\r\n--wheelcam\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n",
      (unsigned)pending->len);
    sent = 0;
  }
  // 帧头和 JPEG 一起提交给 TCP，避免为每帧额外发送一个很小的包。
  size_t offset = sent > partSize ? sent - partSize : 0;
  iovec vec[2];
  msghdr msg = {};
  msg.msg_iov = vec;
  if (sent < partSize) vec[msg.msg_iovlen++] = {part + sent, partSize - sent};
  vec[msg.msg_iovlen++] = {pending->buf + offset, pending->len - offset};
  int n = sendmsg(viewer.fd(), &msg, MSG_DONTWAIT);
  if (n <= 0) {
    if (!n || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) stopStream();
    return;
  }
  lastWrite = millis();
  sent += n;
  if (sent == partSize + pending->len) {
    esp_camera_fb_return(pending);
    pending = nullptr;
  }
}

static void setupWeb() {
  AudioIO::setup(server, network);
  server.on("/api/status", HTTP_GET, []() { server.send(200, "application/json", statusJson()); });
  server.on("/api/ota/enter", HTTP_POST, []() {
    if (otaCheckAuth(server, network)) server.send(200, "application/json", requestBoot());
  });
  server.on("/capture.jpg", HTTP_GET, capture);
  server.on("/stream.mjpg", HTTP_GET, startStream);
  server.on("/", HTTP_GET, []() {
    if (!otaCheckAuth(server, network)) return;
    server.sendHeader("Cache-Control", "no-store");
    server.send_P(200, "text/html; charset=utf-8", previewPage);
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
    WiFi.setSleep(false);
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
    AudioIO::stop();
    if (viewer.fd() >= 0) stopStream();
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
      AudioIO::stop();
      stopStream();
      MDNS.end();
      server.stop();
    }
    online = connected;
    if (online) {
      server.handleClient();
      if (!enterAt) pumpStream();
    }
    else if (millis() - lastConnect >= 30000) {
      lastConnect = millis();
      WiFi.reconnect();
    }
  }
  delay(1);
}

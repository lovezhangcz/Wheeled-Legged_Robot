/* =============================================================================
 * 桌面双轮足机器人 —— BOOT 常驻局域网 OTA 升级器
 * -----------------------------------------------------------------------------
 * 分区表：partitions.csv（factory = 本工程，ota_0 / ota_1 = APP 双槽，各 2176KB）
 * 首次烧录：USB-C 烧本工程到 factory (0x10000)，同时烧入自定义分区表。
 * 工作流程：
 *   1) 上电运行 boot，连接共同局域网（优先静态 IP，便于 boot/app 用同一地址）；
 *   2) 电脑浏览器访问 http://<IP>/ 或 http://wheelrobot.local/ ；
 *   3) 首次使用先在页面填写路由器 SSID/密码并保存重启；
 *   4) 上传 app 工程编译出的 .bin，自动写入另一 OTA 槽位并切换启动分区；
 *   5) 重启后进入 APP；后续升级由 APP 的 /ota/enter 或 BOOT 键触发回到本工程。
 * 安全说明：本工程运行期间电机完全不输出，但切换进 boot 瞬间机器人会失去平衡，
 *           升级操作务必将机器人平放、支起或断电后再执行。
 * ============================================================================= */
#include "ota_common.h"
#include "boot_flash.h"
#include "ble_ota.h"
#include <cJSON.h>
#if defined(CONFIG_IDF_TARGET_ESP32S3) && !defined(CONFIG_ESPTOOLPY_FLASHMODE_DIO)
#error "This board needs DIO 80 MHz (FlashMode=dio) for reliable OTA flash reads"
#endif

#define BOOT_AP_SSID   "ZHX_Robot_Boot"
#define BOOT_AP_PASS   OTA_DEFAULT_AP_PASS
#define BOOT_LED_PIN   48    // DevKitC-1 板载 RGB 电源指示，仅作心跳

WebServer server(80);
RobotNetConfig netCfg;
bool hasNetCfg = false;
bool wifiConnected = false;
static bool webStarted = false;
static bool apStarted = false;
static bool tryingWifi = false;
static RobotNetConfig candidate;
static uint32_t wifiSince;
static const char *wifiResult = "idle";
static char bootId[17];

// 升级状态
static esp_ota_handle_t otaHandle = 0;
static const esp_partition_t *updateTarget = nullptr;
static bool uploadAuthorized = false;
static bool uploadStarted = false;
static bool updateDone = false;
static bool rebootPending = false;
static uint32_t rebootAt = 0;
static String updateResult = "";
static String targetLabel = "";
static uint32_t writtenBytes = 0;

static const String htmlHead =
  "<!DOCTYPE html><html lang='zh-CN'><head><meta charset='utf-8'>"
  "<meta name='viewport' content='width=device-width,initial-scale=1'>"
  "<title>轮腿机器人 BOOT / OTA</title>"
  "<style>body{font-family:system-ui,sans-serif;max-width:720px;margin:24px auto;"
  "padding:0 16px;color:#222;line-height:1.6}"
  "h1,h2{color:#0b5cad}section{border:1px solid #d8e1ea;border-radius:8px;"
  "padding:14px 18px;margin:16px 0}label{display:block;margin:8px 0 2px;font-weight:600}"
  "input,button{font:inherit;padding:6px 10px}input[type=text],input[type=password]"
  "{width:100%;box-sizing:border-box}button{cursor:pointer;background:#0b5cad;"
  "color:#fff;border:0;border-radius:5px;padding:8px 16px;margin:6px 6px 0 0}"
  "button.secondary{background:#607d8b}button.warn{background:#c62828}"
  ".ok{color:#1b7a3d;font-weight:600}.bad{color:#c62828;font-weight:600}"
  "code{background:#f2f5f8;padding:2px 5px;border-radius:3px}small{color:#666}"
  "</style></head><body>";

void scheduleReboot(uint32_t delayMs) {
  rebootPending = true;
  rebootAt = millis() + delayMs;
}

static String ipInput(const char *name, const IPAddress &ip) {
  char buf[20];
  snprintf(buf, sizeof(buf), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
  return String("<input type='text' name='") + name + "' value='" + buf + "'>";
}

static String htmlAttribute(String value) {
  value.replace("&", "&amp;");
  value.replace("'", "&#39;");
  value.replace("<", "&lt;");
  value.replace(">", "&gt;");
  return value;
}

static void handleRoot() {
  if (!otaCheckAuth(server, netCfg)) return;

  String page = htmlHead;
  page += "<h1>轮腿机器人 · BOOT 局域网升级</h1>";
  page += "<section><h2>当前状态</h2>";
  page += "<p>构建信息：<code>" + otaBuildInfo("BOOT") + "</code></p>";
  page += "<p>WiFi：" + String(wifiConnected ? "<span class='ok'>已连接局域网</span>" :
                                             "<span class='bad'>AP 配网模式</span>") +
          "　IP：<code>" + (wifiConnected ? WiFi.localIP().toString() : WiFi.softAPIP().toString()) +
          "</code>　mDNS：<code>http://" + String(netCfg.mdnsName) + ".local/</code></p>";
  page += "<p>当前分区：<code>" + otaCurrentPartition() +
          "</code>　下次启动：<code>" + otaBootPartition() +
          "</code>　上一可用槽位：<code>" + (otaPrevSlot().length() ? otaPrevSlot() : "(无)") +
          "</code></p>";
  page += "<p><small>升级期间机器人电机无输出；进入 boot 瞬间会失去平衡，请放平或支起机器人。</small></p>";
  page += "</section>";

  // 固件上传
  page += "<section><h2>上传 APP 固件 (.bin)</h2>";
  page += "<p>自动写入另一 OTA 槽位（A/B 轮换），成功后切换启动分区并重启。</p>";
  if (updateResult.length()) {
    page += "<p>" + updateResult + "</p>";
  }
  page += "<form method='POST' action='/update' enctype='multipart/form-data'>"
          "<input type='file' name='firmware' accept='.bin' required> "
          "<button type='submit'>上传并升级</button></form></section>";

  // 配网
  page += "<section><h2>局域网 / OTA 配网</h2>";
  page += "<p><small>ESP32-S3 仅支持 2.4GHz；建议使用静态 IP，使 boot 与 app 保持同一地址。</small></p>";
  page += "<form method='POST' action='/wifi'>";
  page += "<label>路由器 SSID (2.4G)</label><input type='text' name='ssid' value='" + htmlAttribute(netCfg.ssid) + "'>";
  page += "<label>路由器密码</label><input type='password' name='pass' autocomplete='new-password' placeholder='留空保持不变'>";
  page += "<label>OTA 登录用户名</label><input type='text' name='ota_user' value='" + htmlAttribute(netCfg.otaUser) + "'>";
  page += "<label>OTA 登录密码</label><input type='password' name='ota_pass' autocomplete='new-password' placeholder='留空保持不变'>";
  page += "<label>mDNS 主机名</label><input type='text' name='mdns' value='" + htmlAttribute(netCfg.mdnsName) + "'>";
  page += "<label><input type='checkbox' name='static_ip' value='1'" +
          String(netCfg.useStaticIP ? " checked" : "") + "> 使用静态 IP</label>";
  page += "<label>静态 IP</label>" + ipInput("local_ip", netCfg.localIP);
  page += "<label>网关</label>" + ipInput("gateway", netCfg.gateway);
  page += "<label>子网掩码</label>" + ipInput("subnet", netCfg.subnet);
  page += "<label>DNS</label>" + ipInput("dns", netCfg.dns);
  page += "<button type='submit'>保存配置并重启</button></form></section>";

  // 操作
  page += "<section><h2>启动与回滚</h2>";
  page += "<form method='POST' action='/bootapp'><button type='submit'>直接启动 APP</button></form>";
  page += "<form method='POST' action='/rollback'><button class='warn' type='submit'>回滚到上一可用槽位</button></form>";
  page += "<form method='POST' action='/reboot'><button class='secondary' type='submit'>重启 BOOT</button></form>";
  page += "</section></body></html>";

  server.send(200, "text/html; charset=utf-8", page);
}

static void handleWifiSave() {
  if (!otaCheckAuth(server, netCfg)) return;

  strlcpy(netCfg.ssid, server.arg("ssid").c_str(), sizeof(netCfg.ssid));
  if (server.arg("pass").length()) strlcpy(netCfg.password, server.arg("pass").c_str(), sizeof(netCfg.password));
  strlcpy(netCfg.otaUser, server.arg("ota_user").c_str(), sizeof(netCfg.otaUser));
  if (server.arg("ota_pass").length()) strlcpy(netCfg.otaPassword, server.arg("ota_pass").c_str(), sizeof(netCfg.otaPassword));
  strlcpy(netCfg.mdnsName, server.arg("mdns").c_str(), sizeof(netCfg.mdnsName));
  netCfg.useStaticIP = server.hasArg("static_ip");
  if (server.hasArg("local_ip")) netCfg.localIP.fromString(server.arg("local_ip").c_str());
  if (server.hasArg("gateway"))  netCfg.gateway.fromString(server.arg("gateway").c_str());
  if (server.hasArg("subnet"))   netCfg.subnet.fromString(server.arg("subnet").c_str());
  if (server.hasArg("dns"))      netCfg.dns.fromString(server.arg("dns").c_str());
  if (netCfg.otaPassword[0] == '\0') strlcpy(netCfg.otaPassword, OTA_DEFAULT_OTA_PASS, sizeof(netCfg.otaPassword));
  if (netCfg.mdnsName[0] == '\0') strlcpy(netCfg.mdnsName, OTA_DEFAULT_MDNS, sizeof(netCfg.mdnsName));

  if (!otaNetSave(netCfg)) {
    otaNetLoad(netCfg);
    server.send(500, "text/plain", "NVS save failed");
    return;
  }
  hasNetCfg = netCfg.ssid[0] != 0;
  Serial.println("[OTA] Network config saved, rebooting...");
  server.send(200, "text/html; charset=utf-8",
              htmlHead + "<h1>配置已保存</h1><p>机器人即将重启并连接路由器。</p>"
              "<p>新地址：<code>http://" + String(netCfg.useStaticIP ? netCfg.localIP.toString() : "DHCP") +
              "/</code> 或 <code>http://" + String(netCfg.mdnsName) + ".local/</code></p></body></html>");
  scheduleReboot(1500);
}

/* 固件上传回调：Arduino-ESP32 WebServer 通过 upload.status 区分 START/WRITE/END */
static void handleUpload(HTTPUpload &upload) {
  if (upload.status == UPLOAD_FILE_START) {
    uploadAuthorized = false;
    uploadStarted = false;
    updateDone = false;
    updateResult = "";
    writtenBytes = 0;

    if (!server.authenticate(netCfg.otaUser, netCfg.otaPassword)) {
      server.requestAuthentication();
      return;
    }
    if (!upload.filename.endsWith(".bin")) {
      updateResult = "<span class='bad'>仅接受 .bin 固件文件</span>";
      return;
    }
    // 自动选择另一个 OTA app 分区（A/B 轮换）
    updateTarget = bootUpdateTarget();
    if (updateTarget == nullptr) {
      updateResult = "<span class='bad'>找不到可用的 OTA 分区，请检查分区表</span>";
      return;
    }
    if (upload.totalSize > 0 && upload.totalSize > updateTarget->size) {
      updateResult = "<span class='bad'>固件过大（" + String(upload.totalSize) +
                     " > 分区 " + String(updateTarget->size) + " 字节）</span>";
      return;
    }
    // 记录升级前的启动槽位，便于回滚
    String before = bootLastApp();
    if (before == "ota_0" || before == "ota_1") otaSetPrevSlot(before);

    esp_err_t err = esp_ota_begin(updateTarget, OTA_SIZE_UNKNOWN, &otaHandle);
    if (err != ESP_OK) {
      updateResult = "<span class='bad'>esp_ota_begin 失败: " + String(esp_err_to_name(err)) + "</span>";
      return;
    }
    targetLabel = String(updateTarget->label);
    uploadAuthorized = true;
    uploadStarted = true;
    Serial.printf("[OTA] Upload start: %s -> %s (%u bytes)\n",
                  upload.filename.c_str(), targetLabel.c_str(), (unsigned)upload.totalSize);
    return;
  }

  if (upload.status == UPLOAD_FILE_WRITE) {
    if (!uploadAuthorized || !uploadStarted) return;
    esp_err_t err = esp_ota_write(otaHandle, upload.buf, upload.currentSize);
    if (err != ESP_OK) {
      esp_ota_abort(otaHandle);
      uploadAuthorized = false;
      uploadStarted = false;
      updateResult = "<span class='bad'>写入失败: " + String(esp_err_to_name(err)) + "</span>";
      return;
    }
    writtenBytes += upload.currentSize;
    return;
  }

  if (upload.status == UPLOAD_FILE_ABORTED && uploadStarted) {
    esp_ota_abort(otaHandle);
    uploadStarted = uploadAuthorized = false;
    return;
  }
  if (upload.status == UPLOAD_FILE_END) {
    if (!uploadAuthorized || !uploadStarted) return;
    esp_err_t err = esp_ota_end(otaHandle);
    uploadAuthorized = false;
    uploadStarted = false;
    if (err != ESP_OK) {
      updateResult = "<span class='bad'>校验失败: " + String(esp_err_to_name(err)) + "</span>";
      return;
    }
    if (writtenBytes == 0 || writtenBytes > updateTarget->size) {
      updateResult = "<span class='bad'>固件大小异常: " + String(writtenBytes) + " 字节</span>";
      return;
    }
    err = esp_ota_set_boot_partition(updateTarget);
    if (err != ESP_OK) {
      updateResult = "<span class='bad'>切换启动分区失败: " + String(esp_err_to_name(err)) + "</span>";
      return;
    }
    updateDone = true;
    updateResult = "<span class='ok'>升级成功！已写入 " + targetLabel + "（" +
                   String(writtenBytes) + " 字节），重启后进入 APP。</span>";
    Serial.printf("[OTA] Upgrade OK -> %s (%u bytes)\n", targetLabel.c_str(), (unsigned)writtenBytes);
  }
}

static void handleUpdatePost() {
  if (!otaCheckAuth(server, netCfg)) return;
  if (!server.header("Content-Type").startsWith("multipart/") || !updateDone) {
    if (updateResult.length() == 0) updateResult = "<span class='bad'>未收到有效固件</span>";
    server.send(400, "text/html; charset=utf-8",
                htmlHead + "<h1>升级失败</h1><p>" + updateResult +
                "</p><p><a href='/'>返回</a></p></body></html>");
    return;
  }
  server.send(200, "text/html; charset=utf-8",
              htmlHead + "<h1>升级成功</h1><p>" + updateResult +
              "</p><p>3 秒后自动重启进入 APP…</p>"
              "<script>setTimeout(function(){location.href='/reboot';},3000);</script>"
              "</body></html>");
  scheduleReboot(3200);
}

static void handleBootApp() {
  if (!otaCheckAuth(server, netCfg)) return;
  String cur = bootLastApp();
  String target;
  if (cur == "ota_0" || cur == "ota_1") {
    target = cur;
  } else {
    String prev = otaPrevSlot();
    target = (prev == "ota_0" || prev == "ota_1") ? prev : "ota_0";
  }
  bool ok = otaSetBootPartition(target.c_str());
  server.send(200, "text/html; charset=utf-8",
              htmlHead + "<h1>启动 APP</h1><p>目标分区 <code>" + target + "</code>：" +
              (ok ? "<span class='ok'>已设置</span>" : "<span class='bad'>失败</span>") +
              "</p><p>即将重启…</p></body></html>");
  if (ok) scheduleReboot(1200);
}

static void handleRollback() {
  if (!otaCheckAuth(server, netCfg)) return;
  String prev = otaPrevSlot();
  bool ok = (prev == "ota_0" || prev == "ota_1") && otaSetBootPartition(prev.c_str());
  server.send(200, "text/html; charset=utf-8",
              htmlHead + "<h1>回滚</h1><p>目标分区 <code>" + prev + "</code>：" +
              (ok ? "<span class='ok'>已设置</span>" : "<span class='bad'>无可回滚槽位</span>") +
              "</p><p>即将重启…</p></body></html>");
  if (ok) scheduleReboot(1200);
}

static void handleReboot() {
  if (!otaCheckAuth(server, netCfg)) return;
  server.send(200, "text/html; charset=utf-8",
              htmlHead + "<h1>重启中</h1><p>请稍候…</p></body></html>");
  scheduleReboot(800);
}

static void handleStatus() {
  if (!otaCheckAuth(server, netCfg)) return;
  String json = "{";
  json += "\"role\":\"boot\",\"lan_ota\":1,";
  json += "\"boot_id\":\"" + String(bootId) + "\",";
  const auto *target = bootUpdateTarget();
  json += "\"target\":\"" + String(target ? target->label : "") + "\",";
  json += "\"build\":\"" + String(__DATE__) + " " + __TIME__ + "\",";
  json += "\"wifi\":\"" + String(wifiConnected ? "sta" : "ap") + "\",";
  json += "\"ip\":\"" + (wifiConnected ? WiFi.localIP().toString() : WiFi.softAPIP().toString()) + "\",";
  json += "\"running\":\"" + otaCurrentPartition() + "\",";
  json += "\"next_boot\":\"" + otaBootPartition() + "\",";
  json += "\"prev_slot\":\"" + otaPrevSlot() + "\",";
  json += "\"mdns\":\"" + String(netCfg.mdnsName) + ".local\"";
  json += "}";
  server.send(200, "application/json", json);
}

/* ---------------- 机器可读 JSON API（供脚本 / AI 自动闭环） ---------------- */

static void handleApiHealth() {
  server.send(200, "application/json", String("{\"ok\":true,\"role\":\"boot\",\"boot_id\":\"") + bootId + "\"}");
}

// WebServer 先处理请求体再调用 POST handler。用 raw 回调按块写入，避免缓冲整个镜像。
static bool rawActive = false;
static char rawError[128];

static void handleRawFlash() {
  if (server.header("Content-Type") != "application/octet-stream") return;
  HTTPRaw &raw = server.raw();
  if (raw.status == RAW_START) {
    rawError[0] = 0;
    rawActive = false;
    if (!server.authenticate(netCfg.otaUser, netCfg.otaPassword)) return;
    if (server.hasHeader("X-Robot-Boot") && server.header("X-Robot-Boot") != bootId) {
      strlcpy(rawError, "wrong boot session", sizeof(rawError));
      return;
    }
    const int size = server.clientContentLength();
    if (size <= 0 || tryingWifi || rebootPending || uploadStarted) {
      strlcpy(rawError, "invalid length or busy", sizeof(rawError));
      return;
    }
    rawActive = bootFlashBegin(size, rawError, sizeof(rawError));
  } else if (rawActive && (raw.status == RAW_ABORTED ||
             (raw.status == RAW_WRITE && !bootFlashWrite(raw.buf, raw.currentSize, rawError, sizeof(rawError))))) {
    bootFlashAbort();
    rawActive = false;
  }
}

static void handleApiFlash() {
  if (!otaCheckAuth(server, netCfg)) return;
  if (server.header("Content-Type") != "application/octet-stream") {
    server.send(415, "application/json", "{\"ok\":false,\"error\":\"need application/octet-stream\"}");
    return;
  }
  if (!rawActive) {
    server.send(400, "application/json", String("{\"ok\":false,\"error\":\"") + rawError + "\"}");
    return;
  }
  rawActive = false;
  if (!bootFlashEnd(rawError, sizeof(rawError))) {
    server.send(400, "application/json", String("{\"ok\":false,\"error\":\"") + rawError + "\"}");
    return;
  }
  server.send(200, "application/json",
              String("{\"ok\":true,\"target\":\"") + otaBootPartition() +
              "\",\"bytes\":" + String(server.clientContentLength()) + ",\"reboot\":true}");
  scheduleReboot(1500);
}

static void handleApiBootApp() {
  if (!otaCheckAuth(server, netCfg)) return;
  String cur = bootLastApp();
  String target = (cur == "ota_0" || cur == "ota_1") ? cur
                : ((otaPrevSlot() == "ota_0" || otaPrevSlot() == "ota_1") ? otaPrevSlot() : "ota_0");
  bool ok = otaSetBootPartition(target.c_str());
  server.send(ok ? 200 : 500, "application/json",
              String("{\"ok\":") + (ok ? "true" : "false") + ",\"target\":\"" + target + "\"}");
  if (ok) scheduleReboot(1000);
}

static void handleApiRollback() {
  if (!otaCheckAuth(server, netCfg)) return;
  String prev = otaPrevSlot();
  bool ok = (prev == "ota_0" || prev == "ota_1") && otaSetBootPartition(prev.c_str());
  server.send(ok ? 200 : 500, "application/json",
              String("{\"ok\":") + (ok ? "true" : "false") + ",\"target\":\"" + prev + "\"}");
  if (ok) scheduleReboot(1000);
}

/* ---------------- BLE 升级闭环（BOOT 侧） ---------------- */

// 配网由 BOOT 处理。BLE 保持在线，连接成功后才持久化，失败时恢复旧网络。
static void beginStation(const RobotNetConfig &cfg) {
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  if (WiFi.getMode() & WIFI_STA) WiFi.STA.disconnect(false, 500);
  WiFi.mode(apStarted ? WIFI_AP_STA : WIFI_STA);
  WiFi.setAutoReconnect(true);
  if (cfg.useStaticIP) WiFi.config(cfg.localIP, cfg.gateway, cfg.subnet, cfg.dns);
  else {
    IPAddress zero(0,0,0,0);
    WiFi.config(zero, zero, zero);
  }
  wifiConnected = false;
  wifiSince = millis();
  WiFi.begin(cfg.ssid, cfg.password);
}

static void pollStation() {
  if (!tryingWifi && !hasNetCfg) return;
  const RobotNetConfig &want = tryingWifi ? candidate : netCfg;
  const bool online = WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0,0,0,0)
                      && WiFi.SSID() == want.ssid;
  if (tryingWifi && (online || millis() - wifiSince > 20000)) {
    tryingWifi = false;
    if (online && otaNetSave(candidate)) {
      netCfg = candidate;
      hasNetCfg = true;
      wifiResult = "saved";
    } else {
      wifiResult = online ? "save_failed" : "connect_failed";
      if (online) otaNetSave(netCfg);
      if (hasNetCfg) beginStation(netCfg);
      else WiFi.mode(apStarted ? WIFI_AP : WIFI_OFF);
      return;
    }
  }
  if (online && !wifiConnected) {
    if (!webStarted) startWeb();
    if (MDNS.begin(netCfg.mdnsName)) MDNS.addService("http", "tcp", 80);
  }
  if (!online && wifiConnected) MDNS.end();
  wifiConnected = online;
  if (!online && !tryingWifi && millis() - wifiSince > 30000) {
    wifiSince = millis();
    WiFi.reconnect();
  }
}

static void wifiCommand(const char *json, char *reply, size_t cap) {
  cJSON *root = cJSON_Parse(json);
  const char *ssid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "ssid"));
  const char *pass = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "pass"));
  if (tryingWifi || rebootPending || uploadStarted || bootFlashReady()) {
    snprintf(reply, cap, "{\"ok\":false,\"error\":\"busy\"}");
  } else if (!ssid || !ssid[0] || strlen(ssid) > 32 || !pass || strlen(pass) > 64 ||
             (pass[0] && strlen(pass) < 8)) {
    snprintf(reply, cap, "{\"ok\":false,\"error\":\"invalid wifi fields\"}");
  } else {
    candidate = netCfg;
    strlcpy(candidate.ssid, ssid, sizeof(candidate.ssid));
    strlcpy(candidate.password, pass, sizeof(candidate.password));
    candidate.useStaticIP = false;
    tryingWifi = true;
    wifiResult = "connecting";
    if (wifiConnected) MDNS.end();
    beginStation(candidate);
    snprintf(reply, cap, "{\"ok\":true,\"action\":\"wifi_set\"}");
  }
  cJSON_Delete(root);
}

static bool bleBootCommand(const char *json, char *reply, size_t cap) {
  char cmd[32];
  if (!bleJsonString(json, "cmd", cmd, sizeof(cmd))) return false;
  if (!strcmp(cmd, "wifi_set")) {
    wifiCommand(json, reply, cap);
    return true;
  }
  if (!strcmp(cmd, "wifi_status")) {
    snprintf(reply, cap,
             "{\"ok\":true,\"saved\":%s,\"connected\":%s,\"result\":\"%s\",\"ip\":\"%s\",\"boot_id\":\"%s\"}",
             hasNetCfg ? "true" : "false", wifiConnected ? "true" : "false", wifiResult,
             wifiConnected ? WiFi.localIP().toString().c_str() : "0.0.0.0", bootId);
    return true;
  }
  if (!strcmp(cmd, "status")) {
    const auto *target = bootUpdateTarget();
    snprintf(reply, cap,
             "{\"role\":\"boot\",\"proto\":2,\"lan_ota\":1,\"target\":\"%s\",\"last_app\":\"%s\",\"offset\":%u,\"ip\":\"%s\",\"rssi\":%d,\"running\":\"%s\","
             "\"next_boot\":\"%s\",\"prev_slot\":\"%s\",\"build\":\"%s %s\","
             "\"uptime_ms\":%u,\"ble_mtu\":%u,\"mdns\":\"%s.local\"}",
             target ? target->label : "", bootLastApp().c_str(), target ? (unsigned)target->address : 0,
             !webStarted ? "0.0.0.0" : (wifiConnected ? WiFi.localIP().toString() : WiFi.softAPIP().toString()).c_str(),
             wifiConnected ? WiFi.RSSI() : 0,
             otaCurrentPartition().c_str(), otaBootPartition().c_str(),
             otaPrevSlot().c_str(), __DATE__, __TIME__, (unsigned)millis(),
             (unsigned)bleOtaMtu(), netCfg.mdnsName);
    return true;
  }
  if (tryingWifi) {
    snprintf(reply, cap, "{\"ok\":false,\"error\":\"wifi busy\"}");
    return true;
  }
  if (!strcmp(cmd, "net_set")) {
    RobotNetConfig cfg;
    otaNetLoad(cfg);
    bleJsonString(json, "ssid", cfg.ssid, sizeof(cfg.ssid));
    bleJsonString(json, "pass", cfg.password, sizeof(cfg.password));
    char pass[33] = {0};
    if (bleJsonString(json, "ota_pass", pass, sizeof(pass)) && pass[0]) {
      strncpy(cfg.otaPassword, pass, sizeof(cfg.otaPassword) - 1);
    }
    bool st = false;
    if (bleJsonBool(json, "static", st)) cfg.useStaticIP = st;
    uint32_t ip = 0, gw = 0, sn = 0, dns = 0;
    if (bleJsonUInt(json, "ip", ip))
      cfg.localIP = IPAddress((ip >> 24) & 0xFF, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF);
    if (bleJsonUInt(json, "gw", gw))
      cfg.gateway = IPAddress((gw >> 24) & 0xFF, (gw >> 16) & 0xFF, (gw >> 8) & 0xFF, gw & 0xFF);
    if (bleJsonUInt(json, "sn", sn))
      cfg.subnet = IPAddress((sn >> 24) & 0xFF, (sn >> 16) & 0xFF, (sn >> 8) & 0xFF, sn & 0xFF);
    if (bleJsonUInt(json, "dns", dns))
      cfg.dns = IPAddress((dns >> 24) & 0xFF, (dns >> 16) & 0xFF, (dns >> 8) & 0xFF, dns & 0xFF);
    if (!otaNetSave(cfg)) {
      snprintf(reply, cap, "{\"ok\":false,\"error\":\"NVS save failed\"}");
      return true;
    }
    snprintf(reply, cap, "{\"ok\":true,\"action\":\"net_set\",\"reboot\":true}");
    scheduleReboot(1500);
    return true;
  }
  if (strstr(json, "\"bootapp\"") != nullptr) {
    String cur = bootLastApp();
    String target = (cur == "ota_0" || cur == "ota_1") ? cur
                  : ((otaPrevSlot() == "ota_0" || otaPrevSlot() == "ota_1") ? otaPrevSlot() : "ota_0");
    bool ok = otaSetBootPartition(target.c_str());
    snprintf(reply, cap, "{\"ok\":%s,\"target\":\"%s\",\"reboot\":%s}",
             ok ? "true" : "false", target.c_str(), ok ? "true" : "false");
    if (ok) scheduleReboot(1500);
    return true;
  }
  if (strstr(json, "\"rollback\"") != nullptr) {
    String prev = otaPrevSlot();
    bool ok = (prev == "ota_0" || prev == "ota_1") && otaSetBootPartition(prev.c_str());
    snprintf(reply, cap, "{\"ok\":%s,\"target\":\"%s\",\"reboot\":%s}",
             ok ? "true" : "false", prev.c_str(), ok ? "true" : "false");
    if (ok) scheduleReboot(1500);
    return true;
  }
  if (strstr(json, "\"reboot\"") != nullptr) {
    snprintf(reply, cap, "{\"ok\":true,\"action\":\"reboot\"}");
    scheduleReboot(1000);
    return true;
  }
  return false;
}

static int bleBootFwBegin(uint32_t size, uint32_t crc, char *err, size_t cap) {
  (void)crc;   /* CRC 由 ble_proto 层累计并在 fw_end 校验 */
  if (tryingWifi || rebootPending || uploadStarted) { snprintf(err, cap, "busy"); return -1; }
  return bootFlashBegin(size, err, cap) ? 0 : -1;
}
static int bleBootFwWrite(const uint8_t *data, size_t len, char *err, size_t cap) {
  return bootFlashWrite(data, len, err, cap) ? 0 : -1;
}
static int bleBootFwEnd(bool reboot, char *err, size_t cap) {
  if (!bootFlashEnd(err, cap)) return -1;
  if (reboot) scheduleReboot(1500);
  return 0;
}
static void bleBootFwAbort() { bootFlashAbort(); }

static const BleOtaHandlers bleBootHandlers = {
  "boot",
  bleBootCommand,
  bleBootFwBegin,
  bleBootFwWrite,
  bleBootFwEnd,
  bleBootFwAbort,
  nullptr
};

static void startWeb() {
  webStarted = true;
  const char *headers[] = {"Content-Type", "X-Robot-Boot"};
  server.collectHeaders(headers, 2);
  server.on("/", HTTP_GET, handleRoot);
  server.on("/wifi", HTTP_POST, handleWifiSave);
  server.on("/update", HTTP_POST, handleUpdatePost, []() {
    if (server.header("Content-Type").startsWith("multipart/")) handleUpload(server.upload());
  });
  server.on("/bootapp", HTTP_POST, handleBootApp);
  server.on("/rollback", HTTP_POST, handleRollback);
  server.on("/reboot", HTTP_POST, handleReboot);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/api/health", HTTP_GET, handleApiHealth);
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/flash", HTTP_POST, handleApiFlash, handleRawFlash);
  server.on("/api/bootapp", HTTP_POST, handleApiBootApp);
  server.on("/api/rollback", HTTP_POST, handleApiRollback);
  server.begin();
}

void setup() {
  Serial.begin(115200);
  delay(200);
  pinMode(BOOT_LED_PIN, OUTPUT);
  pinMode(0, INPUT_PULLUP);
  hasNetCfg = otaNetLoad(netCfg);
  // 未配网时优先 BLE，短按 BOOT 开热点，减少 USB 供电时的负载。
  snprintf(bootId, sizeof(bootId), "%08x%08x", (unsigned)esp_random(), (unsigned)esp_random());
  bleOtaStart(&bleBootHandlers, "ZHX_TEC");
  if (hasNetCfg) beginStation(netCfg);
}

void loop() {
  // 固件会话独占 Flash。BLE 回调只入队，避免与 HTTP 上传并发操作分区。
  if (!bootFlashReady() && !rebootPending) {
    pollStation();
    if (!apStarted && !tryingWifi && !wifiConnected && digitalRead(0) == LOW) {
      WiFi.persistent(false);
      WiFi.mode(hasNetCfg ? WIFI_AP_STA : WIFI_AP);
      apStarted = WiFi.softAP(BOOT_AP_SSID, BOOT_AP_PASS);
      if (apStarted && !webStarted) startWeb();
    }
    if (webStarted && !tryingWifi) server.handleClient();
  }
  bleOtaPoll();
  if (!bleOtaConnected()) delay(2);

  // AP 模式慢闪指示；局域网连接常亮
  static uint32_t lastBlink = 0;
  if (!wifiConnected && millis() - lastBlink > 800) {
    lastBlink = millis();
    digitalWrite(BOOT_LED_PIN, !digitalRead(BOOT_LED_PIN));
  } else if (wifiConnected) {
    digitalWrite(BOOT_LED_PIN, HIGH);
  }

  if (rebootPending && millis() >= rebootAt) {
    esp_restart();
  }
}

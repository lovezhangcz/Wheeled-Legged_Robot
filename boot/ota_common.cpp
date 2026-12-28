/* ota_common.cpp —— boot 与 app 工程共用的局域网 OTA 基础模块 */
#include "ota_common.h"

static uint32_t ipToU32(const IPAddress &ip) {
  return ((uint32_t)ip[0] << 24) | ((uint32_t)ip[1] << 16) |
         ((uint32_t)ip[2] << 8)  | (uint32_t)ip[3];
}

static IPAddress u32ToIp(uint32_t v) {
  return IPAddress((v >> 24) & 0xFF, (v >> 16) & 0xFF,
                   (v >> 8) & 0xFF, v & 0xFF);
}

RobotNetConfig::RobotNetConfig() {
  ssid[0] = '\0';
  password[0] = '\0';
  strlcpy(otaUser, OTA_DEFAULT_OTA_USER, sizeof(otaUser));
  strlcpy(otaPassword, OTA_DEFAULT_OTA_PASS, sizeof(otaPassword));
  strlcpy(mdnsName, OTA_DEFAULT_MDNS, sizeof(mdnsName));
  useStaticIP = false;
  localIP = IPAddress(192, 168, 1, OTA_DEFAULT_HOST);
  gateway = IPAddress(192, 168, 1, 1);
  subnet  = IPAddress(255, 255, 255, 0);
  dns     = IPAddress(192, 168, 1, 1);
}

bool otaNetLoad(RobotNetConfig &cfg) {
  Preferences prefs;
  if (!prefs.begin(OTA_NVS_NAMESPACE, false)) return false;
  bool found = prefs.isKey("ssid");
  if (found) {
    strlcpy(cfg.ssid, prefs.getString("ssid", "").c_str(), sizeof(cfg.ssid));
    strlcpy(cfg.password, prefs.getString("pass", "").c_str(), sizeof(cfg.password));
    strlcpy(cfg.otaUser, prefs.getString("ota_user", OTA_DEFAULT_OTA_USER).c_str(), sizeof(cfg.otaUser));
    strlcpy(cfg.otaPassword, prefs.getString("ota_pass", OTA_DEFAULT_OTA_PASS).c_str(), sizeof(cfg.otaPassword));
    strlcpy(cfg.mdnsName, prefs.getString("mdns", OTA_DEFAULT_MDNS).c_str(), sizeof(cfg.mdnsName));
    cfg.useStaticIP = prefs.getBool("static_ip", true);
    uint32_t ip = prefs.getUInt("local_ip", 0);
    uint32_t gw = prefs.getUInt("gateway", 0);
    uint32_t sn = prefs.getUInt("subnet", 0);
    uint32_t dn = prefs.getUInt("dns", 0);
    if (ip) cfg.localIP = u32ToIp(ip);
    if (gw) cfg.gateway = u32ToIp(gw);
    if (sn) cfg.subnet  = u32ToIp(sn);
    if (dn) cfg.dns     = u32ToIp(dn);
  }
  prefs.end();
  return found && cfg.ssid[0] != '\0';
}

bool otaNetSave(const RobotNetConfig &cfg) {
  Preferences prefs;
  if (!prefs.begin(OTA_NVS_NAMESPACE, false)) return false;
  prefs.putString("ssid", cfg.ssid);
  prefs.putString("pass", cfg.password);
  prefs.putString("ota_user", cfg.otaUser);
  prefs.putString("ota_pass", cfg.otaPassword);
  prefs.putString("mdns", cfg.mdnsName);
  prefs.putBool("static_ip", cfg.useStaticIP);
  prefs.putUInt("local_ip", ipToU32(cfg.localIP));
  prefs.putUInt("gateway",  ipToU32(cfg.gateway));
  prefs.putUInt("subnet",   ipToU32(cfg.subnet));
  prefs.putUInt("dns",      ipToU32(cfg.dns));
  prefs.end();
  RobotNetConfig saved;
  otaNetLoad(saved);
  return !strcmp(saved.ssid, cfg.ssid) && !strcmp(saved.password, cfg.password) &&
         !strcmp(saved.otaUser, cfg.otaUser) && !strcmp(saved.otaPassword, cfg.otaPassword) &&
         !strcmp(saved.mdnsName, cfg.mdnsName) && saved.useStaticIP == cfg.useStaticIP &&
         (!cfg.useStaticIP || (saved.localIP == cfg.localIP && saved.gateway == cfg.gateway &&
                               saved.subnet == cfg.subnet && saved.dns == cfg.dns));
}

bool otaNetConnect(const RobotNetConfig &cfg, uint32_t timeoutMs,
                   const char *fallbackApSsid, const char *fallbackApPass) {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  if (cfg.useStaticIP) {
    WiFi.config(cfg.localIP, cfg.gateway, cfg.subnet, cfg.dns);
  } else {
    IPAddress none(0, 0, 0, 0);
    WiFi.config(none, none, none, none);
  }

  if (cfg.ssid[0] != '\0') {
    Serial.printf("[OTA] Connecting WiFi: %s\n", cfg.ssid);
    WiFi.begin(cfg.ssid, cfg.password);
    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < timeoutMs) {
      delay(250);
      Serial.print('.');
    }
    Serial.println();
  }

  if (WiFi.status() == WL_CONNECTED) {
    if (cfg.mdnsName[0] != '\0' && MDNS.begin(cfg.mdnsName)) {
      MDNS.addService("http", "tcp", OTA_HTTP_PORT);
      Serial.printf("[OTA] mDNS: http://%s.local" OTA_HTTP_SUFFIX "/\n", cfg.mdnsName);
    }
    Serial.printf("[OTA] Connected! IP: %s  MAC: %s\n",
                  WiFi.localIP().toString().c_str(), WiFi.macAddress().c_str());
    return true;
  }

  Serial.println("[OTA] WiFi connect failed.");
  if (fallbackApSsid != nullptr && fallbackApSsid[0] != '\0') {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(fallbackApSsid, fallbackApPass ? fallbackApPass : OTA_DEFAULT_AP_PASS);
    Serial.printf("[OTA] Fallback AP: %s / %s  IP: %s\n",
                  fallbackApSsid, fallbackApPass ? fallbackApPass : OTA_DEFAULT_AP_PASS,
                  WiFi.softAPIP().toString().c_str());
  }
  return false;
}

bool otaCheckAuth(WebServer &server, const RobotNetConfig &cfg) {
  if (cfg.otaPassword[0] == '\0') return true;
  if (!server.authenticate(cfg.otaUser, cfg.otaPassword)) {
    server.requestAuthentication();
    return false;
  }
  return true;
}

String otaCurrentPartition() {
  const esp_partition_t *p = esp_ota_get_running_partition();
  return p ? String(p->label) : String("unknown");
}

String otaBootPartition() {
  const esp_partition_t *p = esp_ota_get_boot_partition();
  return p ? String(p->label) : String("unknown");
}

String otaPrevSlot() {
  Preferences prefs;
  if (!prefs.begin(OTA_NVS_NAMESPACE, true)) return "";
  String s = prefs.getString("prev_slot", "");
  prefs.end();
  return s;
}

void otaSetPrevSlot(const String &label) {
  Preferences prefs;
  if (!prefs.begin(OTA_NVS_NAMESPACE, false)) return;
  prefs.putString("prev_slot", label);
  prefs.end();
}

bool otaSetBootPartition(const char *label) {
  if (label == nullptr || label[0] == '\0') return false;
  const esp_partition_t *target = esp_partition_find_first(
      ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, label);
  if (target == nullptr) {
    Serial.printf("[OTA] Partition not found: %s\n", label);
    return false;
  }
  esp_err_t err = esp_ota_set_boot_partition(target);
  Serial.printf("[OTA] Set boot partition -> %s : %s\n", label, esp_err_to_name(err));
  return err == ESP_OK;
}

String otaBuildInfo(const char *role) {
  String s = String(role) + " | built " + __DATE__ + " " + __TIME__ +
             " | running=" + otaCurrentPartition() +
             " | next_boot=" + otaBootPartition();
  return s;
}

void otaPrintStatus(const char *role) {
  Serial.println("==========================================");
  Serial.printf("[OTA] %s\n", otaBuildInfo(role).c_str());
  Serial.printf("[OTA] IP: %s | AP IP: %s\n",
                WiFi.localIP().toString().c_str(), WiFi.softAPIP().toString().c_str());
  Serial.printf("[OTA] prev_slot: %s\n", otaPrevSlot().c_str());
  Serial.println("==========================================");
}

bool otaEnterFactory() {
  // 切换到 factory 会清空 otadata，在这之前可靠保存来源，供下一次 A/B 选槽。
  String current = otaCurrentPartition();
  Preferences prefs;
  bool saved = (current == "ota_0" || current == "ota_1") && prefs.begin(OTA_NVS_NAMESPACE, false);
  if (saved) {
    saved = prefs.putString("last_app", current) == current.length();
    prefs.end();
  }
  return saved && otaSetBootPartition("factory");
}

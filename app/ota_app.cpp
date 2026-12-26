/* ota_app.cpp —— APP 工程侧的局域网 OTA 入口 */
#include "ota_app.h"
#include <atomic>

#define OTA_BOOT_KEY_PIN     0      // DevKitC-1 板载 BOOT 键（运行时作普通输入）
#define OTA_KEY_HOLD_MS      3000
#define OTA_HTTP_REBOOT_DELAY_MS 1500

static WebServer *otaServer = nullptr;
static OtaStopMotorsCallback stopMotorsCb = nullptr;
static std::atomic<uint32_t> enterBootAt{0};      // 0 = 未触发
static uint32_t bootKeySince = 0;
static std::atomic<bool> otaEntering{false};

static RobotNetConfig otaCfg() {
  RobotNetConfig cfg;
  otaNetLoad(cfg);
  return cfg;
}

static void handleOtaEnter() {
  RobotNetConfig cfg = otaCfg();
  if (!otaCheckAuth(*otaServer, cfg)) return;
  if (enterBootAt == 0 && !otaEntering) {
    otaAppRequestEnterBoot(OTA_HTTP_REBOOT_DELAY_MS);
    Serial.println("[OTA] Enter boot requested via HTTP");
  }
  otaServer->send(200, "text/html; charset=utf-8",
    "<!DOCTYPE html><html lang='zh-CN'><head><meta charset='utf-8'>"
    "<title>进入升级模式</title></head><body>"
    "<h2>正在安全停车并重启进入 BOOT 升级模式…</h2>"
    "<p>稍后刷新同一地址（或 <code>http://" + String(cfg.mdnsName) +
    ".local/</code>）即可上传新固件。</p>"
    "<p><small>请先将机器人平放或支起，避免失稳。</small></p>"
    "</body></html>");
}

static void handleOtaStatus() {
  RobotNetConfig cfg = otaCfg();
  if (!otaCheckAuth(*otaServer, cfg)) return;
  String json = "{";
  json += "\"role\":\"app\",";
  json += "\"build\":\"" + String(__DATE__) + " " + __TIME__ + "\",";
  json += "\"ip\":\"" + WiFi.localIP().toString() + "\",";
  json += "\"running\":\"" + otaCurrentPartition() + "\",";
  json += "\"next_boot\":\"" + otaBootPartition() + "\",";
  json += "\"prev_slot\":\"" + otaPrevSlot() + "\",";
  json += "\"mdns\":\"" + String(cfg.mdnsName) + ".local\"";
  json += "}";
  otaServer->send(200, "application/json", json);
}

void otaAppSetup(WebServer *server, OtaStopMotorsCallback stopCb) {
  otaServer = server;
  stopMotorsCb = stopCb;
  pinMode(OTA_BOOT_KEY_PIN, INPUT_PULLUP);

  if (otaServer != nullptr) {
    otaServer->on("/ota/enter", HTTP_GET, handleOtaEnter);
    otaServer->on("/ota/enter", HTTP_POST, handleOtaEnter);
    otaServer->on("/ota/status", HTTP_GET, handleOtaStatus);
  }
  Serial.printf("[OTA] APP OTA endpoints ready | running=%s | built %s %s\n",
                otaCurrentPartition().c_str(), __DATE__, __TIME__);
}

void otaAppRequestEnterBoot(uint32_t delayMs) {
  if (enterBootAt == 0 && !otaEntering) {
    enterBootAt = millis() + (delayMs < 300 ? 300 : delayMs);
  }
}

bool otaAppPoll() {
  if (otaEntering) return true;

  // BOOT 键长按 3 秒触发（无需网络，救急用）
  if (digitalRead(OTA_BOOT_KEY_PIN) == LOW) {
    if (bootKeySince == 0) {
      bootKeySince = millis();
    } else if (millis() - bootKeySince >= OTA_KEY_HOLD_MS) {
      bootKeySince = 0;
      enterBootAt = millis() + 300;
      Serial.println("[OTA] Enter boot requested via BOOT button");
    }
  } else {
    bootKeySince = 0;
  }

  const uint32_t deadline = enterBootAt.load();
  if (deadline) {
    otaEntering = true;
    if (stopMotorsCb != nullptr) stopMotorsCb();
    // 先停机，再等另一核发完 BLE 或 HTTP 应答。
    int32_t remaining = (int32_t)(deadline - millis());
    delay(remaining > 300 ? remaining : 300);
    // 切换到 factory 会清空 otadata，在这之前可靠保存来源，供下一次 A/B 选槽。
    String current = otaCurrentPartition();
    Preferences prefs;
    bool saved = (current == "ota_0" || current == "ota_1") && prefs.begin(OTA_NVS_NAMESPACE, false);
    if (saved) {
      saved = prefs.putString("last_app", current) == current.length();
      prefs.end();
    }
    if (!saved || !otaSetBootPartition("factory")) {
      Serial.println("[OTA] Could not enter factory, restarting current APP");
    }
    Serial.println("[OTA] Rebooting into BOOT...");
    esp_restart();
    return true;
  }
  return false;
}

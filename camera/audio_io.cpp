#include "audio_io.h"
#include <driver/i2s_std.h>
#include <sys/socket.h>
#include <mutex>

namespace AudioIO {
// Classic ESP32: the parallel camera already owns I2S0. Do not use I2S_NUM_AUTO.
static constexpr int rate = 16000, frames = 160;  // 10 ms per DMA buffer
static constexpr int maxBytes = rate * 2 * 5;
static std::mutex guard;
using Lock = std::lock_guard<std::mutex>;
static TaskHandle_t worker;
static void run(void *);
static i2s_chan_handle_t tx, rx;
static esp_err_t error;
static uint32_t idleSince;
static NetworkClient listener;
static int slot;
static uint8_t mic[frames * 6];  // 60 ms of mono 8 kHz PCM16
static size_t micLen, micPos;
static uint32_t lastSend;
static int32_t baseline;
static unsigned warmup;
static int32_t stereo[frames * 2];
static int16_t *clip;
static size_t received, playBytes, played;
static bool uploading;

static void releaseClip() {
  free(clip);
  clip = nullptr;
  uploading = false;
  received = playBytes = played = 0;
}

static void closeBus() {
  if (listener.fd() >= 0) listener.stop();
  releaseClip();
  if (rx) { i2s_channel_disable(rx); i2s_del_channel(rx); rx = nullptr; }
  if (tx) { i2s_channel_disable(tx); i2s_del_channel(tx); tx = nullptr; }
}

void stop() {
  Lock lock(guard);
  closeBus();
}

static bool start() {
  idleSince = millis();
  if (tx) return true;
  i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
  channel.dma_desc_num = 6;
  channel.dma_frame_num = frames;
  channel.auto_clear_after_cb = true; // underrun = silence, never repeat the last sound
  i2s_std_config_t bus = {
    .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(rate),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED,
      .bclk = GPIO_NUM_14, .ws = GPIO_NUM_15,
      .dout = GPIO_NUM_13, // MAX98357A DIN
      .din = GPIO_NUM_2    // ICS-43434 SD
    }
  };
  error = i2s_new_channel(&channel, &tx, &rx);
  if (!error) error = i2s_channel_init_std_mode(tx, &bus);
  if (!error) error = i2s_channel_init_std_mode(rx, &bus);
  if (!error) error = i2s_channel_enable(tx);
  if (!error) error = i2s_channel_enable(rx);
  if (!error && !worker &&
      xTaskCreate(run, "audio1", 4096, nullptr, 3, &worker) != pdPASS) error = ESP_ERR_NO_MEM;
  if (!error) return true;
  Serial.printf("[I2S1] %s\n", esp_err_to_name(error));
  closeBus();
  return false;
}

String status() {
  Lock lock(guard);
  return String("{\"active\":") + (tx ? "true" : "false") +
         ",\"listening\":" + (listener.fd() >= 0 ? "true" : "false") +
         ",\"playing\":" + (playBytes ? "true" : "false") +
         ",\"error\":" + String(error) + "}";
}

static void listen(WebServer &s) {
  Lock lock(guard);
  String side = s.arg("slot");
  if (side.length() && side != "left" && side != "right") {
    s.send(400, "text/plain", "Invalid slot");
    return;
  }
  if (listener.fd() >= 0 && listener.connected()) {
    s.send(409, "text/plain", "Microphone busy");
    return;
  }
  if (!start()) { s.send(503, "text/plain", "I2S1 unavailable"); return; }
  slot = side == "right" ? 1 : 0;
  micLen = micPos = 0;
  baseline = 0;
  warmup = 1600; // discard 200 ms of startup transients and queued samples
  listener = s.client();
  listener.setNoDelay(true);
  static const char headers[] =
    "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
    "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
  if (listener.print(headers) != sizeof(headers) - 1) listener.stop();
  lastSend = millis();
}

static void pumpMic() {
  if (!listener.connected() || millis() - lastSend > 3000) {
    listener.stop();
    return;
  }
  if (micPos == micLen) micPos = micLen = 0;
  // Aggregate 60 ms per TCP write to leave airtime for video.
  if (!micPos) {
    for (int i = 0; i < 6 && micLen + frames <= sizeof(mic); ++i) {
      size_t bytes = 0;
      esp_err_t e = i2s_channel_read(rx, stereo, sizeof(stereo), &bytes, 0);
      if (e == ESP_ERR_TIMEOUT) break;
      if (e != ESP_OK || bytes != sizeof(stereo)) {
        error = e != ESP_OK ? e : ESP_ERR_INVALID_SIZE;
        listener.stop();
        return;
      }
      // 24 valid bits left-aligned. Average pairs, then send 8 kHz S16LE.
      for (size_t j = slot; j + 2 < bytes / sizeof(int32_t); j += 4) {
        int32_t sample = (stereo[j] >> 9) + (stereo[j+2] >> 9);
        baseline += (sample - baseline) >> 5; // remove DC bias, ~40 Hz corner
        if (warmup) { --warmup; continue; }
        sample = constrain((sample - baseline) >> 5, -32768, 32767); // 8x voice gain
        mic[micLen++] = sample & 255;
        mic[micLen++] = (sample >> 8) & 255;
      }
    }
  }
  if (micLen < sizeof(mic)) return;
  int n = send(listener.fd(), mic + micPos, micLen - micPos, MSG_DONTWAIT);
  if (n > 0) {
    micPos += n;
    lastSend = millis();
  } else if (!n || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
    listener.stop();
  }
}

// Keep partial POST data out of the DAC. The entire bounded clip must arrive first.
static void receive(WebServer &s, const RobotNetConfig &net) {
  if (s.header("Content-Type") != "application/octet-stream") return;
  Lock lock(guard);
  HTTPRaw &raw = s.raw();
  if (raw.status == RAW_START) {
    int bytes = s.clientContentLength();
    if (playBytes || bytes < 2 || bytes > maxBytes || bytes % 2 ||
        !s.authenticate(net.otaUser, net.otaPassword)) return;
    releaseClip();
    clip = static_cast<int16_t *>(ps_malloc(bytes));
    uploading = clip != nullptr;
  } else if (uploading && raw.status == RAW_WRITE) {
    if (received + raw.currentSize > size_t(s.clientContentLength())) { releaseClip(); return; }
    memcpy(reinterpret_cast<uint8_t *>(clip) + received, raw.buf, raw.currentSize);
    received += raw.currentSize;
  } else if (uploading && raw.status == RAW_ABORTED) releaseClip();
}

static void pumpSpeaker() {
  for (int i = 0; i < 6 && played < playBytes; ++i) {
    size_t count = min(size_t(frames), (playBytes - played) / 2);
    for (size_t j = 0; j < count; ++j) {
      // Duplicate mono on both slots. Limit peak to 1/8 full scale.
      stereo[2*j] = stereo[2*j+1] = int32_t(clip[played/2+j]) * 8192;
    }
    if (count < frames) memset(stereo + 2*count, 0, (frames - count)*8);
    size_t written = 0;
    esp_err_t e = i2s_channel_write(tx, stereo, sizeof(stereo), &written, 0);
    played += min(count * 2, written / 4);
    if (e == ESP_ERR_TIMEOUT) break;
    if (e != ESP_OK) { error = e; releaseClip(); return; }
  }
  if (played == playBytes) releaseClip();
}

// Camera capture and HTTP uploads may block loop(). Only this task services DMA.
static void run(void *) {
  for (;;) {
    bool active;
    {
      Lock lock(guard);
      active = tx != nullptr;
      if (active) {
        if (playBytes || uploading || listener.fd() >= 0) idleSince = millis();
        if (playBytes) pumpSpeaker();
        if (listener.fd() >= 0) pumpMic();
        if (millis() - idleSince > 500) closeBus();
      }
    }
    vTaskDelay(pdMS_TO_TICKS(active ? 4 : 30));
  }
}

void setup(WebServer &s, const RobotNetConfig &net) {
  const char *headers[] = {"Content-Type"};
  s.collectHeaders(headers, 1);
  s.on("/audio.pcm", HTTP_GET, [&s, &net]() {
    if (otaCheckAuth(s, net)) listen(s);
  });
  s.on("/api/audio/stop", HTTP_POST, [&s, &net]() {
    if (!otaCheckAuth(s, net)) return;
    stop();
    s.send(200, "application/json", "{\"ok\":true}");
  });
  s.on("/api/audio/play", HTTP_POST, [&s, &net]() {
    if (!otaCheckAuth(s, net)) return;
    Lock lock(guard);
    if (s.header("Content-Type") != "application/octet-stream" || s.clientContentLength() < 2 ||
        s.clientContentLength() > maxBytes || s.clientContentLength() % 2) {
      s.send(400, "text/plain", "Expected 16 kHz S16LE mono, max 5 s");
    } else if (playBytes) {
      s.send(409, "text/plain", "Speaker busy");
    } else if (!uploading || received != size_t(s.clientContentLength()) || !start()) {
      releaseClip();
      s.send(503, "text/plain", "Audio unavailable");
    } else {
      uploading = false;
      playBytes = received;
      s.send(202, "application/json", "{\"ok\":true}");
    }
  }, [&s, &net]() { receive(s, net); });
}
}

/* ble_proto.c —— BLE 升级闭环协议层实现（标准 C99，无 Arduino 依赖） */
#include "ble_proto.h"
#include <string.h>

void ble_line_init(ble_line_t *l) {
  if (l == 0) return;
  l->len = 0;
  l->overflow = 0;
  l->buf[0] = '\0';
}

int ble_line_feed(ble_line_t *l, const uint8_t *data, size_t len,
                  char *out, size_t out_cap) {
  size_t i;
  if (l == 0 || data == 0 || out == 0 || out_cap == 0) return 0;
  l->overflow = 0;

  for (i = 0; i < len; i++) {
    uint8_t ch = data[i];
    if (ch == '\n') {
      size_t n = l->len;
      if (n >= out_cap) n = out_cap - 1;
      memcpy(out, l->buf, n);
      out[n] = '\0';
      l->len = 0;
      l->buf[0] = '\0';
      return 1;
    }
    if (ch == '\r') continue;
    if (l->len + 1 >= BLE_PROTO_MAX_LINE) {
      l->overflow = 1;
      l->len = 0;
      l->buf[0] = '\0';
      return 0;
    }
    l->buf[l->len++] = (char)ch;
  }
  l->buf[l->len] = '\0';
  return 0;
}

size_t ble_proto_split(const char *line, size_t len, size_t max_payload,
                       uint8_t *out, size_t out_cap, size_t *offset) {
  size_t avail, n;
  if (line == 0 || out == 0 || offset == 0 || max_payload == 0) return 0;
  if (*offset >= len) return 0;
  avail = len - *offset;
  n = avail < max_payload ? avail : max_payload;
  if (n > out_cap) n = out_cap;
  memcpy(out, line + *offset, n);
  *offset += n;
  return n;
}

uint32_t ble_proto_crc32(const uint8_t *data, size_t len, uint32_t crc) {
  size_t i;
  uint32_t c = ~crc;   /* 上一轮的标准 CRC32 还原为内部寄存器值 */
  if (data == 0) return ~c;
  for (i = 0; i < len; i++) {
    int b;
    c ^= (uint32_t)data[i];
    for (b = 0; b < 8; b++) {
      c = (c >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(c & 1u)));
    }
  }
  return ~c;
}

void ble_fw_begin(ble_fw_state_t *s, uint32_t size, uint32_t crc) {
  if (s == 0) return;
  s->expected_size = size;
  s->received = 0;
  s->crc = 0;          /* 从 0 开始递推，结果即标准 CRC32 */
  s->packets = 0;
  s->active = (size > 0) ? 1u : 0u;
  (void)crc;
}

int ble_fw_feed(ble_fw_state_t *s, const uint8_t *chunk, size_t len) {
  if (s == 0 || !s->active || chunk == 0) return -1;
  if ((uint64_t)s->received + (uint64_t)len > (uint64_t)s->expected_size) return -2;
  s->crc = ble_proto_crc32(chunk, len, s->crc);
  s->received += (uint32_t)len;
  s->packets++;
  return 0;
}

int ble_fw_complete(const ble_fw_state_t *s) {
  if (s == 0 || !s->active) return 0;
  return (s->received == s->expected_size) ? 1 : 0;
}

void ble_fw_abort(ble_fw_state_t *s) {
  if (s == 0) return;
  memset(s, 0, sizeof(*s));
}

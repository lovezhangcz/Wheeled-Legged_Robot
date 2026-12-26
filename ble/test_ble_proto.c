/* test_ble_proto.c —— 协议层自测（标准 C，可由 GCC 编译链接） */
#include "ble_proto.h"
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { failures++; } } while (0)

int main(void) {
  ble_line_t l;
  char line[BLE_PROTO_MAX_LINE];
  uint8_t out[64];
  size_t off = 0;
  ble_fw_state_t fw;
  const uint8_t msg[] = "123456789";
  uint32_t crc, crc_part;

  /* 1. 分片重组 + CRLF */
  ble_line_init(&l);
  CHECK(ble_line_feed(&l, (const uint8_t *)"{\"cmd\":\"pin", 11, line, sizeof(line)) == 0);
  CHECK(ble_line_feed(&l, (const uint8_t *)"g\"}\r\n", 5, line, sizeof(line)) == 1);
  CHECK(strcmp(line, "{\"cmd\":\"ping\"}") == 0);

  /* 2. TX 分片 */
  off = 0;
  CHECK(ble_proto_split(line, strlen(line), 6, out, sizeof(out), &off) == 6);
  CHECK(memcmp(out, "{\"cmd\"", 6) == 0);
  CHECK(ble_proto_split(line, strlen(line), 6, out, sizeof(out), &off) == 6);
  CHECK(ble_proto_split(line, strlen(line), 6, out, sizeof(out), &off) == 2);
  CHECK(ble_proto_split(line, strlen(line), 6, out, sizeof(out), &off) == 0);

  /* 3. CRC32 标准向量 */
  crc = ble_proto_crc32(msg, 9, 0);
  CHECK(crc == 0xCBF43926u);
  crc_part = ble_proto_crc32(msg, 4, 0);
  crc_part = ble_proto_crc32(msg + 4, 5, crc_part);
  CHECK(crc_part == 0xCBF43926u);   /* 分段递推与整体一致 */

  /* 4. 固件会话 */
  ble_fw_begin(&fw, 9, crc);
  CHECK(fw.active == 1);
  CHECK(ble_fw_feed(&fw, msg, 4) == 0);
  CHECK(ble_fw_feed(&fw, msg + 4, 5) == 0);
  CHECK(ble_fw_complete(&fw) == 1);
  CHECK(fw.crc == 0xCBF43926u);
  CHECK(fw.received == 9);
  CHECK(ble_fw_feed(&fw, msg, 1) == -2); /* 超长拒绝 */
  ble_fw_abort(&fw);
  CHECK(fw.active == 0);
  CHECK(ble_fw_complete(&fw) == 0);

  return failures == 0 ? 0 : 1;
}

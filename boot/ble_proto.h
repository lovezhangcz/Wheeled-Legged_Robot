/* ble_proto.h —— BLE 升级闭环的纯 C 协议层（与平台无关，可用 GCC 编译校验）
 * 约定：
 *   - JSON 命令/响应为 UTF-8 文本，以 '\n' 结尾；
 *   - RX 特征可能把一条命令拆成多次 onWrite，使用 ble_line_t 重组；
 *   - TX 特征受 MTU 限制，使用 ble_proto_split 分片 notify；
 *   - 固件二进制流走独立 FW 特征，用 CRC32 校验完整性。
 */
#ifndef BLE_PROTO_H
#define BLE_PROTO_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BLE_PROTO_MAX_LINE   1024u   /* 单条 JSON 命令/响应上限 */
#define BLE_PROTO_MAX_TX     512u    /* TX 缓冲上限（MTU 517 -> 514 字节） */

typedef struct {
  char   buf[BLE_PROTO_MAX_LINE];
  size_t len;
  uint8_t overflow;
} ble_line_t;

void ble_line_init(ble_line_t *l);

/* 追加数据；返回 1 表示凑齐一条完整行（out 不含 '\n'），0 表示未凑齐 */
int ble_line_feed(ble_line_t *l, const uint8_t *data, size_t len,
                  char *out, size_t out_cap);

/* 将一行按 max_payload 切片；*offset 从 0 开始，返回本次字节数，0 表示已发完 */
size_t ble_proto_split(const char *line, size_t len, size_t max_payload,
                       uint8_t *out, size_t out_cap, size_t *offset);

/* IEEE 802.3 CRC32（与 Python zlib.crc32 完全一致）；crc 为上一轮结果，首轮传 0 */
uint32_t ble_proto_crc32(const uint8_t *data, size_t len, uint32_t crc);

typedef struct {
  uint32_t expected_size;
  uint32_t received;
  uint32_t crc;
  uint16_t packets;
  uint8_t  active;
} ble_fw_state_t;

void ble_fw_begin(ble_fw_state_t *s, uint32_t size, uint32_t crc);
/* 返回 0 成功，-1 未开始/超长，-2 长度溢出 */
int  ble_fw_feed(ble_fw_state_t *s, const uint8_t *chunk, size_t len);
int  ble_fw_complete(const ble_fw_state_t *s);
void ble_fw_abort(ble_fw_state_t *s);

#ifdef __cplusplus
}
#endif

#endif /* BLE_PROTO_H */

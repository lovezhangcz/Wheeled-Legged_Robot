/* boot_flash.h —— BOOT 侧固件写入会话（HTTP /api/flash 与 BLE FW 通道共用） */
#ifndef BOOT_FLASH_H
#define BOOT_FLASH_H

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

bool bootFlashBegin(uint32_t size, char *err, size_t errCap);  /* 提交请求，不阻塞 */
bool bootFlashPoll(char *err, size_t errCap);   /* 主循环执行擦除；true=本次刚就绪 */
bool bootFlashReady();
bool bootFlashWrite(const uint8_t *data, size_t len, char *err, size_t errCap);
bool bootFlashEnd(char *err, size_t errCap);   /* 校验并切换启动分区 */
void bootFlashAbort();
uint32_t bootFlashWritten();

#endif

# 使用本机 GCC 编译 BLE 协议层（默认 xPack ARM GCC；也可用 xtensa-esp32s3-elf-gcc 覆盖 CC）
CC      = D:/toolchain/xpack-arm-none-eabi-gcc-15.2.1-1.1/bin/arm-none-eabi-gcc.exe
AR      = D:/toolchain/xpack-arm-none-eabi-gcc-15.2.1-1.1/bin/arm-none-eabi-ar.exe
OBJCOPY = D:/toolchain/xpack-arm-none-eabi-gcc-15.2.1-1.1/bin/arm-none-eabi-objcopy.exe
CFLAGS  ?= -std=c99 -Wall -Wextra -Werror -Os
LDFLAGS ?= --specs=nosys.specs

.PHONY: all clean check
all: libbleproto.a ble_proto_test.elf ble_proto_test.bin

ble_proto.o: ble_proto.c ble_proto.h
	$(CC) $(CFLAGS) -c $< -o $@

test_ble_proto.o: test_ble_proto.c ble_proto.h
	$(CC) $(CFLAGS) -c $< -o $@

libbleproto.a: ble_proto.o
	$(AR) rcs $@ $^

ble_proto_test.elf: ble_proto.o test_ble_proto.o
	$(CC) $(CFLAGS) $(LDFLAGS) $^ -o $@

ble_proto_test.bin: ble_proto_test.elf
	$(OBJCOPY) -O binary $< $@

check: all
	@echo "GCC build OK: $(CC)"
	@$(AR) t libbleproto.a

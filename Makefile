PLATFORM ?= x86_64
BUILD_PROFILE ?= debug
CC = qcc -Vgcc_nto$(PLATFORM)
OUT = build/$(PLATFORM)-$(BUILD_PROFILE)
CFLAGS = -std=gnu11 -Wall -Wextra -g -O0 -Iinclude
COMMON = src/common/crc32.c src/ipc_security_broker/validate.c
HEADERS = include/protocol.h include/config.h
.PHONY: all clean
all: $(OUT)/ipc_security_broker $(OUT)/ipc_test_client $(OUT)/ipc_event_test $(OUT)/ipc_integration_test $(OUT)/ipc_disconnect_test
$(OUT)/ipc_security_broker: src/ipc_security_broker/main.c $(COMMON) $(HEADERS)
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ src/ipc_security_broker/main.c $(COMMON)
$(OUT)/ipc_test_client: tests/ipc_test_client.c $(COMMON) $(HEADERS)
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ tests/ipc_test_client.c $(COMMON)
$(OUT)/ipc_event_test: tests/ipc_event_test.c $(COMMON) $(HEADERS)
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ tests/ipc_event_test.c $(COMMON)
$(OUT)/ipc_integration_test: tests/ipc_integration_test.c src/common/publisher.c include/publisher.h $(COMMON) $(HEADERS)
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ tests/ipc_integration_test.c src/common/publisher.c $(COMMON)
$(OUT)/ipc_disconnect_test: tests/ipc_disconnect_test.c src/common/publisher.c include/publisher.h $(COMMON) $(HEADERS)
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ tests/ipc_disconnect_test.c src/common/publisher.c $(COMMON)
clean:
	rm -f $(OUT)/ipc_security_broker $(OUT)/ipc_test_client $(OUT)/ipc_event_test $(OUT)/ipc_integration_test $(OUT)/ipc_disconnect_test

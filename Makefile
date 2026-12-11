PLATFORM ?= x86_64
BUILD_PROFILE ?= debug
SENSOR_SYNC_MODE ?= 1
CC = qcc -Vgcc_nto$(PLATFORM)
OUT = build/$(PLATFORM)-$(BUILD_PROFILE)
CFLAGS = -std=gnu11 -Wall -Wextra -g -O0 -Iinclude
SENSOR_CFLAGS = $(CFLAGS) -DSENSOR_SYNC_MODE=$(SENSOR_SYNC_MODE) -Isrc/sensor_node -Isrc/actuator_ctrl
COMMON = src/common/crc32.c src/ipc_security_broker/validate.c
HEADERS = include/protocol.h include/config.h
SENSOR_SUPPORT_SOURCES = src/sensor_node/sensors.c src/sensor_node/telemetry.c src/common/publisher.c src/common/crc32.c src/ipc_security_broker/validate.c
ACTUATOR_SOURCES = src/actuator_ctrl/actuator.c src/actuator_ctrl/watchdog.c
SENSOR_SOURCES = src/sensor_node/main.c $(SENSOR_SUPPORT_SOURCES) $(ACTUATOR_SOURCES)
.PHONY: all clean sensor_node sensor_node_test sensor_anomaly_injection_test sensor_broker_fetch_test actuator_validity_test sensor_actuator_handoff_test sensor_broker_invalid_room_test
all: $(OUT)/ipc_security_broker $(OUT)/ipc_test_client $(OUT)/ipc_event_test $(OUT)/ipc_integration_test $(OUT)/ipc_disconnect_test $(OUT)/sensor_node $(OUT)/sensor_node_test $(OUT)/sensor_broker_fetch_test $(OUT)/sensor_anomaly_injection_test $(OUT)/actuator_validity_test $(OUT)/sensor_actuator_handoff_test $(OUT)/sensor_broker_invalid_room_test
sensor_node: $(OUT)/sensor_node
sensor_node_test: $(OUT)/sensor_node_test
sensor_anomaly_injection_test: $(OUT)/sensor_anomaly_injection_test
sensor_broker_fetch_test: $(OUT)/sensor_broker_fetch_test
actuator_validity_test: $(OUT)/actuator_validity_test
sensor_actuator_handoff_test: $(OUT)/sensor_actuator_handoff_test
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
$(OUT)/sensor_node: $(SENSOR_SOURCES) src/sensor_node/sensors.h src/sensor_node/telemetry.h src/actuator_ctrl/actuator.h $(HEADERS) include/publisher.h
	mkdir -p $(OUT)
	$(CC) $(SENSOR_CFLAGS) -o $@ $(SENSOR_SOURCES)
$(OUT)/sensor_node_test: tests/sensor_node_test.c src/sensor_node/sensors.c src/sensor_node/telemetry.c src/sensor_node/sensors.h src/sensor_node/telemetry.h $(HEADERS)
	mkdir -p $(OUT)
	$(CC) $(SENSOR_CFLAGS) -o $@ tests/sensor_node_test.c src/sensor_node/sensors.c src/sensor_node/telemetry.c
$(OUT)/sensor_broker_fetch_test: tests/sensor_broker_fetch_test.c src/common/crc32.c src/ipc_security_broker/validate.c src/sensor_node/telemetry.h src/sensor_node/sensors.h $(HEADERS)
	mkdir -p $(OUT)
	$(CC) $(SENSOR_CFLAGS) -o $@ tests/sensor_broker_fetch_test.c $(COMMON)
$(OUT)/sensor_anomaly_injection_test: tests/sensor_anomaly_injection_test.c $(SENSOR_SUPPORT_SOURCES) src/sensor_node/sensors.h src/sensor_node/telemetry.h $(HEADERS) include/publisher.h
	mkdir -p $(OUT)
	$(CC) $(SENSOR_CFLAGS) -o $@ tests/sensor_anomaly_injection_test.c $(SENSOR_SUPPORT_SOURCES)
$(OUT)/actuator_validity_test: tests/actuator_validity_test.c src/actuator_ctrl/actuator.c src/actuator_ctrl/actuator.h src/sensor_node/telemetry.h $(HEADERS)
	mkdir -p $(OUT)
	$(CC) $(SENSOR_CFLAGS) -o $@ tests/actuator_validity_test.c src/actuator_ctrl/actuator.c
$(OUT)/sensor_actuator_handoff_test: tests/sensor_actuator_handoff_test.c src/sensor_node/sensors.c src/sensor_node/telemetry.c src/actuator_ctrl/actuator.c src/sensor_node/sensors.h src/sensor_node/telemetry.h src/actuator_ctrl/actuator.h $(HEADERS)
	mkdir -p $(OUT)
	$(CC) $(SENSOR_CFLAGS) -o $@ tests/sensor_actuator_handoff_test.c src/sensor_node/sensors.c src/sensor_node/telemetry.c src/actuator_ctrl/actuator.c
sensor_broker_invalid_room_test: $(OUT)/sensor_broker_invalid_room_test $(OUT)/ipc_security_broker
$(OUT)/sensor_broker_invalid_room_test: tests/sensor_broker_invalid_room_test.c $(SENSOR_SUPPORT_SOURCES) src/sensor_node/sensors.h src/sensor_node/telemetry.h $(HEADERS) include/publisher.h
	mkdir -p $(OUT)
	$(CC) $(SENSOR_CFLAGS) -o $@ tests/sensor_broker_invalid_room_test.c $(SENSOR_SUPPORT_SOURCES)
clean:
	rm -f $(OUT)/ipc_security_broker $(OUT)/ipc_test_client $(OUT)/ipc_event_test $(OUT)/ipc_integration_test $(OUT)/ipc_disconnect_test $(OUT)/sensor_node $(OUT)/sensor_node_test $(OUT)/sensor_broker_fetch_test $(OUT)/sensor_anomaly_injection_test $(OUT)/actuator_validity_test $(OUT)/sensor_actuator_handoff_test $(OUT)/sensor_broker_invalid_room_test

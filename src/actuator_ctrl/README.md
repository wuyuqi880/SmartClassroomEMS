# Member 2 鈥?Actuator and watchdog

The `actuator.c` and `watchdog.c` modules are linked into `sensor_node`, so they run in the same process as Member 1's three building sensor threads. The sensor main thread takes a filtered 15-room snapshot, builds an EMS batch, submits its room state to the actuator, waits for the relay decisions, copies `lamp_on` and `ac_on` into the batch, and then publishes it.

The integrated sensor node initializes the actuator with a `PTHREAD_PRIO_INHERIT` state mutex. The sensor module retains its own independently configured history lock (`SENSOR_SYNC_MODE`). The snapshot handoff copies data between the two protected states; neither lock is held while sending IPC.

Actuator and watchdog thread creation requires `SCHED_FIFO` at their configured priorities. Attribute and create errors are returned to startup and stop the module; there is no default-scheduler fallback.

The actuator preserves `ems_room_t.reserved` when copying a batch. Reserved bit 0 marks invalid/stale sensor data; a zero timestamp or a torn `seq_begin`/`seq_end` pair is also treated as unusable. The agreed fail-safe is to force both lamp and AC off for that room. No separate in-process anomaly message is required: the same room validity state that drives the sensor anomaly reporting controls actuation.

## Build

From the repository root, `make sensor_node` or `make all` builds the integrated executable at `build/x86_64-debug/sensor_node` using QNX SDP 8.0 `qcc`.

To build the standalone Member 2 experiment harness, run from this directory:

```sh
make -f Makefile.actuator
```

The standalone harness remains the measurement tool for Run A/B/C lock comparisons and delay injection. It uses stand-in producer, publisher, and fault-load threads; those results should not be described as full-system measurements.

## Additional regression tests

Build and run on QNX:

    make SENSOR_SYNC_MODE=1 actuator_validity_test sensor_actuator_handoff_test

These tests check invalid-room shutdown, independent valid rooms, reserved-byte preservation, fail-closed handling of undefined bits, and recovery through the actual Sensor Node filter/history/telemetry path. The integrated actuator uses a PI mutex; the sensor history lock is independently configured.

## Integrated checks

Build `make actuator_integration_test`. With a fresh broker running and no other `SENSOR_ID` publisher active, run `./build/x86_64-debug/actuator_integration_test`. It seeds a telemetry batch, checks scheduling policy and priority, exercises the same sensor-to-actuator adapter used by `sensor_node` under normal and delayed operation, tests valid/invalid/stale/torn room behavior and room ID mapping, injects a 60 ms actuator delay, and confirms the watchdog alarm counter advances at the broker. It also checks injected partial initialization failures and clean stop/reinitialization. Restart the broker before the test because it starts publisher and client sequences at 1.

## Runtime behavior

- Lamp is on when confirmed occupancy is nonzero.
- AC is on when the room is occupied and indoor temperature exceeds 24 掳C.
- The actuator records release, start, and finish times against its 20 ms deadline.
- The 50 ms watchdog detects overdue requests and sends `PULSE_ALARM` to the broker when it is available; without a broker it logs locally.
- On Sensor Node shutdown, the watchdog and actuator stop and print their run summaries.

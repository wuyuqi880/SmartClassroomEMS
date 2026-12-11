# Member 2 — Actuator and watchdog

The `actuator.c` and `watchdog.c` modules are linked into `sensor_node`, so they run in the same process as Member 1's three building sensor threads. The sensor main thread takes a filtered 15-room snapshot, builds an EMS batch, submits its room state to the actuator, waits for the relay decisions, copies `lamp_on` and `ac_on` into the batch, and then publishes it.

The integrated sensor node initializes the actuator with a `PTHREAD_PRIO_INHERIT` state mutex. The sensor module retains its own independently configured history lock (`SENSOR_SYNC_MODE`). The snapshot handoff copies data between the two protected states; neither lock is held while sending IPC.

The actuator copies each room's `reserved` byte into `room_state_t` under the configured state lock. `SENSOR_ROOM_RESERVED_INVALID` takes priority over retained occupancy and temperature: the actuator sets both relays off for that room. Other reserved bits are copied unchanged but ignored for control. When bit 0 clears, the normal occupied/temperature rule applies again. No sensor-to-actuator anomaly pulse is used; sensor anomaly alerts continue through the existing broker notification path.

## Build

From the repository root, `make sensor_node` or `make all` builds the integrated executable at `build/x86_64-debug/sensor_node` using QNX SDP 8.0 `qcc`.

To build the standalone Member 2 experiment harness, run from this directory:

```sh
make -f Makefile.actuator
```

From the repository root, build the actuator validity and joint sensor-to-actuator tests with Sensor Node synchronization Mode B, then run them on QNX:

```sh
make SENSOR_SYNC_MODE=1 actuator_validity_test sensor_actuator_handoff_test
./build/x86_64-debug/actuator_validity_test
./build/x86_64-debug/sensor_actuator_handoff_test
```

`actuator_validity_test` covers invalid shutdown, independent valid rooms, reserved-byte copying, ignored undefined bits, and recovery. `sensor_actuator_handoff_test` sends readings through the actual sensor filter, history, and telemetry builder before submitting those telemetry batches to the actuator. It uses Mode B for the Sensor Node history lock and the integrated PTHREAD_PRIO_INHERIT actuator lock. Mode A is not used.

The standalone harness remains the measurement tool for Run A/B/C lock comparisons and delay injection. It uses stand-in producer, publisher, and fault-load threads; those results should not be described as full-system measurements.

## Runtime behavior

- Lamp is on when confirmed occupancy is nonzero.
- AC is on when the room is occupied and indoor temperature exceeds 24 °C.
- The actuator records release, start, and finish times against its 20 ms deadline.
- The 50 ms watchdog detects overdue requests and sends `PULSE_ALARM` to the broker when it is available; without a broker it logs locally.
- On Sensor Node shutdown, the watchdog and actuator stop and print their run summaries.

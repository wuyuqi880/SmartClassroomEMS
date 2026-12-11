# Member 2 — Actuator and watchdog

The `actuator.c` and `watchdog.c` modules are linked into `sensor_node`, so they run in the same process as Member 1's three building sensor threads. The sensor main thread takes a filtered 15-room snapshot, builds an EMS batch, submits its room state to the actuator, waits for the relay decisions, copies `lamp_on` and `ac_on` into the batch, and then publishes it.

The integrated sensor node initializes the actuator with a `PTHREAD_PRIO_INHERIT` state mutex. The sensor module retains its own independently configured history lock (`SENSOR_SYNC_MODE`). The snapshot handoff copies data between the two protected states; neither lock is held while sending IPC.

## Build

From the repository root, `make sensor_node` or `make all` builds the integrated executable at `build/x86_64-debug/sensor_node` using QNX SDP 8.0 `qcc`.

To build the standalone Member 2 experiment harness, run from this directory:

```sh
make -f Makefile.actuator
```

The standalone harness remains the measurement tool for Run A/B/C lock comparisons and delay injection. It uses stand-in producer, publisher, and fault-load threads; those results should not be described as full-system measurements.

## Runtime behavior

- Lamp is on when confirmed occupancy is nonzero.
- AC is on when the room is occupied and indoor temperature exceeds 24 °C.
- The actuator records release, start, and finish times against its 20 ms deadline.
- The 50 ms watchdog detects overdue requests and sends `PULSE_ALARM` to the broker when it is available; without a broker it logs locally.
- On Sensor Node shutdown, the watchdog and actuator stop and print their run summaries.

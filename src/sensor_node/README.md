# Member 1 — Sensor Node

## Scope and architecture

The Sensor Node simulates three buildings with five classrooms per building. One QNX worker thread owns each building and collects one reading per room every `SENSOR_INTERVAL_MS` (100 ms) using a monotonic QNX timer pulse. Occupancy is simulated as a count from 0 through 30; indoor and outdoor temperatures are simulated in degrees Celsius. No physical sensor driver is included.

The workers process readings and append them to a shared 64-entry history. The history also retains the latest filtered reading for each classroom. The main thread obtains all fifteen latest readings under the sensor-data lock and releases the lock before further work. It converts that snapshot to the protocol batch, submits the room values to Member 2's actuator thread, waits for the decision, copies the lamp and AC relay states into the batch, then sends it. Neither the sensor history lock nor actuator state lock is held across IPC.

## Filtering, validity, and history

- Occupancy inputs outside 0–30 are marked invalid, do not update occupancy debounce/stuck state, and preserve the last confirmed occupancy. Ten identical valid readings mark occupancy stuck. An invalid occupancy sample clears a pending confirmation streak so only consecutive valid readings can confirm a change.
- Indoor temperatures are valid from 10–40 C; outdoor temperatures are valid from -10–50 C. NaN and infinities fail these range comparisons and are marked invalid. Invalid temperatures do not enter the rolling average or update the last-valid stuck detector. The average uses the latest three valid samples.
- Ten identical valid temperature samples mark that channel stuck. Anomaly pulses are emitted on entry to invalid/stuck states, not repeatedly while a state persists. A later valid or changed sample clears the corresponding state; the next snapshot reflects recovery.
- The ring stores raw readings after filtering, including invalid readings for history. Each room's published record retains its last complete valid occupancy, temperatures, and original monotonic timestamp. `reserved` bit 0 marks that record stale/invalid while any current occupancy or temperature input is invalid; all other reserved bits remain zero. A room with no valid sample uses zero-initialized sensor fields and timestamp 0, explicitly marked invalid. The complete 15-room batch continues to publish.
- Ring retrieval index 0 is newest. It returns `ENOENT` while empty and `ERANGE` outside the retained count. A latest snapshot returns `EAGAIN` until each of the fifteen rooms has at least one reading.

The implementation remains in `sensors.c`; `ring_buffer.c` is an unused placeholder and is not linked. There is only one active history implementation.

## Synchronization modes

`SENSOR_SYNC_MODE` is selected at build time (`make SENSOR_SYNC_MODE=1 sensor_node`):

| Mode | Value | Behavior | Use |
|---|---:|---|---|
| A — NONE | 0 | Omits the sensor-data mutex. | Unsafe experimental baseline only. Shared history, latest snapshots, and filter state can race with multiple building workers. Do not use for production or claim thread safety. |
| B — MUTEX | 1 | Uses a normal pthread mutex. | Default, safe for concurrent worker/history access. |
| C — PRIO_INHERIT | 2 | Uses a mutex configured with `PTHREAD_PRIO_INHERIT`. | Safe for concurrent worker/history access when supported by the QNX target. |

Modes B/C protect filter state, history, latest-room values, and room sequence updates with the same lock. `print_mutex` serializes console output. Initialization and shutdown are performed by the main thread while workers are quiescent. The shutdown flag is a lock-free C11 `atomic_bool`; the QNX build rejects targets where atomic boolean operations are not always lock-free because the signal handler stores this flag. Building workers check it around the existing periodic `MsgReceivePulse`; timer pulses wake blocked workers within the timer interval. In Mode A the per-room begin/end sequence markers themselves use C11 atomics so a torn sequence pair can be observed without introducing a data race in those markers; the underlying sensor/filter/history data remains intentionally unsynchronized and Mode A is not safe for concurrent production use.

## Protocol mapping and publication

The adapter uses the shared `ems_batch_t` without changing the protocol:

- Global room ID: `((building_id - 1) * 5) + local_room_id`, yielding 1–15 in canonical order.
- Each room retains the `CLOCK_MONOTONIC` nanosecond timestamp of its last complete valid sample; an invalid/stale sample does not replace it.
- Temperatures are rounded to the nearest milli-degree Celsius, with half values rounded away from zero.
- `occupied` is 1 when confirmed occupancy is nonzero, otherwise 0. The sensor adapter initializes `lamp_on` and `ac_on` to zero; the integrated actuator replaces them with its decisions before publishing.
- Every room has its own sequence counter. The room record carries `seq_begin` and `seq_end` around updates; stable records match, while an overlapping Mode A snapshot can preserve a mismatch. These room counters are independent of the enclosing broker batch sequence.
- `reserved` bit 0 is the valid/invalid-stale indicator: zero means current valid data, and `SENSOR_ROOM_RESERVED_INVALID` means invalid or stale data. Bits 1–7 always remain zero. Invalid rooms retain their last complete valid occupancy and temperatures with the original timestamp; rooms without a prior complete valid snapshot stay marked invalid with zero-initialized fields and timestamp 0.

The main thread is the sole owner of `ems_publisher_t`, so batch sends and alert sends are serialized. It opens with sequence 1 for a fresh broker, advances the sequence using the existing helper, and retains the next sequence across connection retries. `ems_publisher_send()` consumes a sequence even when the transport result is uncertain, so reconnect uses the next value rather than replaying the uncertain message. A transport timeout is bounded by the publisher's 3-second send/reply timeout; connection retries wait 1 second. Broker rejections and transport failures are logged separately. Successful replies log the batch sequence and `rtt_ns`.

The actuator and watchdog are started and stopped by the Sensor Node process. The integrated node currently selects `LOCK_PI_MUTEX` for the actuator's private room-state snapshot; `SENSOR_SYNC_MODE` still controls the sensor module's separate history lock. The standalone actuator harness remains the experiment path for comparing lock modes under the controlled priority-inversion workload. The actuator applies its rules to each room and the resulting `lamp_on`/`ac_on` values are included in the published batch.

The actuator preserves `reserved` and treats reserved bit 0, a zero timestamp, or mismatched room sequence markers as invalid input. The fail-safe behavior is both relays off for that room. Sensor anomalies continue to be reported using the existing `PULSE_ANOMALY`; the batch's validity bit is also the actuator's in-process anomaly signal, so no new interface or protocol field is needed.

Anomaly transitions are coalesced per classroom and sent through the existing `PULSE_ANOMALY` broker pulse. Invalid temperature, stuck temperature, invalid occupancy, and stuck occupancy have distinct bits in the mask. The pulse value is `(global_room_id << 8) | anomaly_flag_mask`; the broker logs/counts the pulse and sends its existing data-ready notification. The payload is not returned to clients by the broker. Sensor faults are not classified as `PULSE_ALARM`; no alarm policy was agreed. Local anomaly-monitor pulses and logs remain enabled.

The broker protocol does not expose its last accepted sequence. Within-process reconnection is automatic. To restart only the Sensor Node while keeping the broker alive, read the last accepted `source=1` sequence from the broker log and pass the next value with `--first-seq`; otherwise start the Sensor Node at its default sequence 1 only after starting a fresh broker.

## Build and run on QNX SDP 8.0

Load the QNX environment, then build the implemented IPC, sensor, and integrated actuator targets:

```sh
make -B all
```

The target executables are under `build/x86_64-debug/`. `make all` includes `sensor_node` (with the actuator and watchdog linked into the same process), `sensor_node_test`, `sensor_broker_fetch_test`, and `sensor_anomaly_injection_test`. Analytics remains unimplemented, so this is not a complete EMS build. The standalone actuator harness can still be built separately from `src/actuator_ctrl` with `make -f Makefile.actuator`.

For the priority-inheritance sensor mode, build with `make SENSOR_SYNC_MODE=2 sensor_node sensor_node_test`. Mode A (`SENSOR_SYNC_MODE=0`) is for unsafe experimental comparison only.

Run the sensor unit checks on the QNX target:

```sh
./build/x86_64-debug/sensor_node_test
```

Build and run the broker-backed invalid-room handoff regression in locking Mode B:

```sh
make SENSOR_SYNC_MODE=1 sensor_broker_invalid_room_test
./build/x86_64-debug/sensor_broker_invalid_room_test ./build/x86_64-debug/ipc_security_broker
```

The regression refuses to run if `ubic_broker` is already registered. It starts its own fresh broker with `--quiet`, seeds valid readings for all fifteen rooms through `sensor_process_reading()` and `sensor_data_buffer_insert()`, publishes and fetches a complete batch, injects an indoor NaN through the same processing/history path, and checks the invalid bit plus retained occupied/temperature values and timestamp after broker fetch. It then processes a valid recovery reading, publishes/fetches again, checks the cleared invalid bit and fresh values/timestamp, and stops and joins its broker process with SIGINT. The test owns the broker's SENSOR_ID and CLIENT_ID sequence streams, so run it alone; Mode A is not supported for this concurrent regression.

With a fresh broker running, the test helper deliberately supplies one invalid indoor temperature, maps the detected sensor anomaly to the existing `PULSE_ANOMALY` alert, and checks that the broker anomaly counter increments:

```sh
./build/x86_64-debug/sensor_anomaly_injection_test
```

This helper is separate from the production Sensor Node executable and adds no production injection option.

For a local QNX integration run, start a fresh broker in one terminal:

```sh
./build/x86_64-debug/ipc_security_broker
```

Then start the Sensor Node in another terminal:

```sh
./build/x86_64-debug/sensor_node
```

For a Sensor Node restart with a live broker, use one greater than the broker's last accepted source-1 sequence:

```sh
./build/x86_64-debug/sensor_node --first-seq 1235
```

Replace `1235` with the actual next sequence; this is an example, not a measured project value.

While a fresh broker and Sensor Node are running, verify the real sensor batch through the client side with:

```sh
./build/x86_64-debug/sensor_broker_fetch_test
```

Run this fetch-only test before other `CLIENT_ID` tests on that broker, since it uses client sequence 1. Do not run `ipc_test_client`, `ipc_event_test`, or the publisher integration test at the same time as the Sensor Node; they also publish with `SENSOR_ID` and would contend for its sequence stream.

After capturing the logs, stop the Sensor Node with Ctrl+C and then stop the broker with Ctrl+C. The sensor prints accepted broker sequence/RTT rows and errors; the broker prints accepted batches and anomaly pulses.

## Known limitations

- Readings are simulated; there are no physical sensor drivers.
- Validity uses the Member 3-confirmed reserved bit 0 convention. A room with no valid history has timestamp 0 and zero-initialized fields while marked invalid.
- Sequence continuity across a process restart requires the operator to supply `--first-seq` from broker logs; the broker has no query for its last accepted sensor sequence.
- Mode A has unsynchronized shared state and is not production safe.
- The publisher's RTT is elapsed `MsgSend` time, not sensor-to-actuator end-to-end latency.
- Broker alert notifications expose counters/data-ready pulses; alert details remain in broker logs rather than a telemetry fetch response.
- QNX cross-compilation does not establish QNX runtime behavior; run the target tests and retain logs before reporting results.

### Broker fetch test sequence
Run sensor_broker_fetch_test with a fresh broker and no other source-3 client. For a retained broker, use --first-seq N where N exceeds the last accepted CLIENT_ID sequence in the broker log. Do not run this test concurrently with the analytics client. The replay rule is unchanged.

## Final integration configuration
The normal integration preserves SENSOR_SYNC_MODE=1. The control coordinator and building workers use FIFO 40, and the independent publisher uses FIFO 25 at a nominal 500 ms period. See docs/phase2_compatibility.md for safe experiment options and timing CSV output. The default actuator uses a PI mutex; --experiment-lock sem or mutex is an explicit bounded stress configuration, not normal operation.

# Member 3 — IPC integration handoff (draft for team agreement)

Broker service: `ubic_broker`. QNX SDP 8.0, x86_64. Use `include/protocol.h`, `include/config.h` and `src/common/crc32.c`.

## Member 1 + 2: sensor_node / actuator thread

The Member 1 Sensor Node builds `ems_batch_t` with 15 records, mapping global room IDs as `((building_id - 1) * 5) + local_room_id`. Each room retains the `CLOCK_MONOTONIC` nanosecond timestamp of its last complete valid occupancy/indoor/outdoor reading. Temperatures are converted to milli-degrees Celsius and occupancy is the confirmed occupied/not-occupied value. Actuator fields are zero until Member 2 owns their decisions. Per Member 3's confirmation, `reserved` bit 0 marks invalid/stale room data and all remaining reserved bits are zero; the 15-room batch continues publishing with last-valid values and the original timestamp.

The Sensor Node uses `ems_publisher_open`, `ems_publisher_send`, and `ems_publisher_close`; the helper encodes and sends the batch. The main sensor thread is the sole publisher owner and inspects both transport status and `ems_reply_t.status`. It begins at sequence 1 for a fresh broker and carries the next sequence across an in-process reconnect. To restart only the Sensor Node against a live broker, pass `--first-seq` with a value greater than the broker's last accepted source-1 sequence. The protocol has no query for that sequence, so the operator must obtain it from broker logs. Per-room `seq_begin` and `seq_end` bracket room updates and are independent of the enclosing batch sequence; stable snapshots match, while Mode A may expose an overlapping update as a mismatch.

Sensor fault transitions are sent as the existing `PULSE_ANOMALY` code. The pulse value encodes `(global_room_id << 8) | anomaly_flag_mask`; the broker counts/logs this value and emits its existing data-ready event. No Member 1 `PULSE_ALARM` mapping is used until an alarm policy is agreed. Local sensor anomaly monitoring remains enabled.

## Member 4: telemetry client

Use `name_open` and `MSG_FETCH_LATEST` with `CLIENT_ID`, `CLIENT_TOKEN`, increasing `seq`, `NULL` and zero payload length. Read `reply.latest` only on `EMS_OK`. For asynchronous data-ready notifications, see `tests/ipc_event_test.c`: create a pulse channel, register a secure event with `MsgRegisterEvent`, send `MSG_REGISTER_EVENT`, receive `PULSE_DATA_READY`, then fetch latest. Unregister the event and `name_close` when finished.

## Build

Keep the shared header and CRC implementation consistent across all processes. `make all` builds the broker/test targets and `sensor_node`, which links Member 2's actuator and watchdog into the same Process 1 executable. The sensor history and actuator snapshot use separate locks; the sensor main loop transfers a copied snapshot to the actuator and publishes its relay decisions. Analytics remains pending. Do not run synthetic clients at the same time as actual producers using the same source IDs; restart the broker between independent experiments.

## Evidence and pending work

Phase 5 screenshot observations: `results/phase5_observed_results.txt`. Functional checks 12/12 passed. Disconnect cleanup, concurrent load, scheduling/timing and profiler evidence remain pending. Demo tokens are not cryptographic authentication. Protocol layout/IDs must be approved by all members before final integration. Member 3 has confirmed the reserved validity bit and independent per-room sequence semantics described above.

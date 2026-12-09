# Member 3 — IPC integration handoff (draft for team agreement)
Broker service: ubic_broker. QNX SDP 8.0, x86_64. Use include/protocol.h, include/config.h and src/common/crc32.c.
## Member 1 + 2: sensor_node / actuator thread
Open the broker with name_open(BROKER_NAME, 0). Construct ems_batch_t with 15 ems_room_t records. Fields: timestamp_ns (monotonic), room_id, seq_begin, seq_end, room_temp_mc, outdoor_temp_mc (milli-degrees Celsius), occupied, lamp_on, ac_on, reserved (zero). Use ems_encode(wire, MSG_TELEMETRY_BATCH, SENSOR_ID, SENSOR_TOKEN, seq, &batch, sizeof batch). Send via MsgSend and inspect ems_reply_t.status. Sequence starts at 1 and increases for source 1 during broker lifetime. Coordinate producer order; do not independently reuse sequence numbers.
## Member 4: telemetry client
Use name_open and MSG_FETCH_LATEST with CLIENT_ID, CLIENT_TOKEN, increasing seq, NULL and zero payload length. Read reply.latest only on EMS_OK. For asynchronous data-ready notifications, see tests/ipc_event_test.c: create pulse channel, register secure event with MsgRegisterEvent, send MSG_REGISTER_EVENT, receive PULSE_DATA_READY, fetch latest. Unregister event and name_close when finished.
## Build
Keep the shared header and CRC implementation consistent across all processes. Use the existing Makefile for broker/test programs and integrate other targets after agreement. Do not run synthetic clients at the same time as actual producers using the same source IDs; restart broker between independent experiments.
## Evidence and pending work
Phase 5 screenshot observations: results/phase5_observed_results.txt. Functional checks 12/12 passed. Disconnect cleanup, concurrent load, scheduling/timing and profiler evidence remain pending. Demo tokens are not cryptographic authentication. Protocol layout/IDs must be approved by all members before final integration.

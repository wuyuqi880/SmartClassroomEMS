# Member 3 — IPC completion and test plan
Based on the group EMS report, sections 2.3, 4.3.3, 4.4–4.8 (FR7–FR9).

## Integration contract
The existing wire header, message IDs, room records, tokens and reply layout are unchanged.
Member 1 can include publisher.h and link src/common/publisher.c and src/common/crc32.c. Open an ems_publisher_t with sequence 1 on a fresh broker; call ems_publisher_send with a consistent 15-room snapshot, inspect reply.status, and store returned RTT nanoseconds in the caller's timing buffer. Close when stopping. The helper does not own the periodic publisher thread, sensor state or room lock: coordinate these with Members 1 and 2. On an uncertain transport failure the sequence is consumed. Reconnect with the next sequence; restart the broker before a new independent experiment.
Sensor and watchdog threads can send PULSE_ANOMALY and PULSE_ALARM through ems_publisher_alert using a valid broker connection. Coordinate connection lifetime. These pulses are not authenticated. The broker counts and logs original pulse values, and delivers the client's registered data-ready event for each alert; the client fetches counters to distinguish alert types. The pulse payload itself is not forwarded unchanged. No protocol-layout changes were made.
Member 4 should use the existing secure registration + notify-then-fetch flow, compare anomaly/alarm counters, and coordinate one increasing request sequence for CLIENT_ID.
For timing runs, launch the broker with --quiet to suppress routine per-message console I/O. The broker uses two explicit FIFO workers (base priority 10; QNX message inheritance applies) and SIGINT/SIGTERM shutdown with periodic receive timeout.

## Build and QNX runtime tests
Use QNX SDP 8.0: make -B all. Stop the old broker and launch the newly built broker first. Run the following VS Code launch configurations once in order, without a real sensor or analytics client using the same IDs:
1. QNX: ipc_security_broker (keep running).
2. QNX: ipc_test_client (8 expected cases).
3. QNX: ipc_event_test (4 expected cases).
4. QNX: ipc_integration_test (alert notifications/counters, 100 publisher RTT samples with active event subscription and 100 data-ready notifications).
5. QNX: ipc_disconnect_test (registered child killed by SIGKILL, disconnect counter, telemetry continuity).
6. Stop the broker gracefully using SIGTERM or Ctrl+C from its target terminal; check STOPPED and subscription cleanup logs. Debugger termination may not be graceful.
Save console output, RTT CSV rows, and broker DISCONNECT subscriptions_cleared=1 evidence. Restart the broker before repeating the sequence, as test source sequences are intentionally increasing. The disconnect test verifies broker continuity only, not continued sensing/actuation in the complete system.
## Validation status
QNX cross-build of all five targets succeeded on Windows with -Wall -Wextra on 2026-12-09. Phase 6 runtime screenshots on 2026-12-09 confirm broker startup, 8/8 basic tests, 4/4 event tests, alert notifications and counters, and all three forced-disconnect test checks. The first integration test failed at its same-process connection-close assertion before RTT sampling. The revised test keeps the subscription active, receives one pulse per batch, and leaves process-death testing to the dedicated disconnect test. The revised integration test and independent forced-disconnect test subsequently passed on QNX. All 100 telemetry publications and corresponding notifications succeeded. Broker logs show subscriptions_cleared=1 followed by successful telemetry operations. The 100-sample mean IPC RTT was 0.114660 ms and maximum was 1.946666 ms. See [runtime evidence](../results/ipc_phase6_runtime.md) and [RTT samples](../results/ipc_rtt_100.csv), transcribed from supplied screenshots. Original screenshot files remain in the separate evidence package pending transfer. Graceful shutdown, concurrent-load and scheduling/priority-inheritance verification, profiler traces, actual full-system Run A/B/C and team integration remain pending. No shared protocol change is made by this update.

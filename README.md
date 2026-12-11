# Smart Classroom Energy Management System (EMS)
## IPC prototype
QNX native IPC broker named ubic_broker, with two receive workers and a PTHREAD_PRIO_INHERIT mutex protecting telemetry, sequence tracking, counters and event registrations. Supports token/CRC checks, source/type policy, sequence replay detection, 15-room telemetry storage and fetch, secure event registration and delivery, and disconnect cleanup.
The wire protocol is a team-review draft; numeric IDs, tokens, room layout and replies need agreement. Temperatures are milli-degrees Celsius; timestamps are monotonic nanoseconds. Tokens and CRC are demonstration checks, not cryptographic authentication. Anomaly/alarm pulse counters are not authenticated.
## Build and run
In QNX local terminal: make all
Keep the virtual target running. Stop the previous broker before starting the new executable. Use Ctrl+F5 with the following launch configurations in this order:
1. QNX: ipc_security_broker (leave running).
2. QNX: ipc_test_client (expected RESULT 8/8 passed).
3. QNX: ipc_event_test (expected RESULT 4/4 passed; uses sequence numbers following the basic test).
Check the broker logs for WORKER 1/2, EVENT_REGISTERED, EVENT_DELIVERED, and DISCONNECT subscriptions_cleared=1. Restart the broker before repeating the complete sequence.
## Evidence
Phase 4 original eight-case test passed on the QNX target on 2026-12-09, as shown in the supplied screenshot. Original source and binaries are preserved in results/phase4_snapshot. Phase 5 binaries cross-compiled without warnings. On 2026-12-09, the supplied QNX screenshots showed both workers ready, 8/8 regression cases and 4/4 event cases passed. See results/phase5_observed_results.txt. Phase 6 standalone disconnect cleanup and RTT were subsequently verified; see below. Full-system concurrency/timing measurements remain pending. Do not report expected outputs as observed data.
## Remaining
Team protocol agreement and integration, real concurrency load tests, priority inversion baseline/resolution measurement, one-vCPU setup, profiler traces and timing results, report and video. Current lock protects shared state but logging and notification inside the critical section need profiling; no hard real-time guarantees are claimed.
Development note: event registration uses MsgRegisterEvent on the client, MsgVerifyEvent and MsgDeliverEvent on the server, and MsgUnregisterEvent during client cleanup.

## Sensor and actuator integration
The Sensor Node and Member 2 actuator/watchdog now run in one process. Each sensor snapshot is converted to an EMS batch, processed by the actuator, and published with the resulting lamp and AC relay states. See [sensor module notes](src/sensor_node/README.md) and [integration handoff](docs/integration_handoff.md). The analytics client, UDP receiver and independent host dashboard are now included in the final integration branch. Cross-build is not runtime verification.

## Team collaboration
See [team workflow](docs/team_workflow.md) for branch assignments and integration notes. Final integration takes place on `integration/final-system` with original member branches retained.

## Member 3 — Phase 6
Alert forwarding, publisher interface with monotonic IPC round-trip timing, explicit broker worker scheduling and graceful shutdown, integration and forced-disconnect test programs are implemented. See [Phase 6 integration and test plan](docs/ipc_phase6.md). All five targets cross-compiled successfully. The revised standalone integration and forced-disconnect tests passed on QNX. All 100 data-ready notifications were received; mean RTT 0.114660 ms, maximum RTT 1.946666 ms. See [runtime evidence](results/ipc_phase6_runtime.md) and [RTT samples](results/ipc_rtt_100.csv). Full-system timing, concurrent-load and graceful-shutdown verification remain pending.

## Integrated system build
On Windows initialize the installed QNX SDP environment, then run make all from the repository root. Deploy the three production binaries to the same QNX target: ipc_security_broker, sensor_node, telemetry_genai_client. Run the Python receiver and dashboard on the host. See module READMEs and docs/final_integration_status.md. Use an isolated fresh broker for each security/regression scenario, since tests share source IDs and sequence tracking.

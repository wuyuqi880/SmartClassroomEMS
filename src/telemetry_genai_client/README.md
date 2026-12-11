# Member 4 — Analytics, GenAI offloader and fault-injection prototype

Process 3 prototype for telemetry aggregation, UDP host communication and fault-injection testing. No changes to the existing broker, sensor, shared protocol or actuator implementation. Runtime verification status and integration requirements are documented below.

## Included
- Process 3: named-channel IPC client with secure event registration, notify-and-fetch, 3 s request timeout, one shared increasing CLIENT_ID sequence, reconnect and signal shutdown.
- PI-protected snapshot; SCHED_FIFO aggregator priority 20 / 1 s, UDP worker priority 10 / 5 s, optional bounded CPU load priority 30 / nominal 150 ms busy per 200 ms (300 cycles).
- 15-room validation: global ID, sequence equality/evenness, timestamp age, reserved bits, temperature and binary-state ranges. Invalid and inconsistent rows excluded.
- Power model: 80 W/degree C positive cooling delta; configurable lamp wattage (40 W demonstration assumption only); fixed baseline weekdays 07:00–18:00 on the compressed monotonic simulation clock (Monday starts at the first available batch). Accumulate only complete, fresh, relay-confirmed intervals; gaps are skipped, not silently zero-filled. Energy is null until --relay-ready is explicitly supplied after actuator integration; partial coverage is indicated and cumulative values are estimates, not physical measurements.
- JSON/UDP bridge; Python 3 standard-library receiver, JSONL evidence log, atomic latest.json snapshot; optional local Ollama GenAI, advisory only, never in control path.
- Analytics mock-data assertions, bad-token/CRC/replay harness, isolated two-worker circular-wait-risk test using trylock and consistent ordering, bounded CPU-load mode.

## Build (Windows host CMD)
Initialize your actual SDP installation path, then run:
```cmd
call "<QNX_SDP_ROOT>\qnxsdp-env.bat"
make telemetry_genai_client analytics_test analytics_fault_test
make build/x86_64-debug/ipc_security_broker sensor_node
ntox86_64-readelf -l build/x86_64-debug/telemetry_genai_client
```
Expected QNX interpreter: /usr/lib/ldqnx-64.so.2. Deploy the five binaries to a QNX x86_64 target using QNX Toolkit or SCP with your actual VM address. Do not execute QNX binaries on Windows. All three production processes must run inside the same target.

## Independent tests (QNX guest)
```sh
chmod +x /tmp/analytics_test /tmp/telemetry_genai_client /tmp/analytics_fault_test
/tmp/analytics_test
/tmp/telemetry_genai_client --contention-test
```
Start an isolated fresh broker in another QNX terminal; no other CLIENT_ID=3 client should be running. Then run:
```sh
/tmp/analytics_fault_test
```
Check expected PASS statuses and exit codes; restart the test broker before the next independent scenario, or supply a --first-seq higher than its last accepted source-3 request. Do not run fault test against the team demo.

## End-to-end demo (requires actual verification)
On Windows install Python 3 if necessary. For the QEMU user-networking setup:
```cmd
python host\receiver.py --port 5005
```
Check results/member4/telemetry.jsonl and results/member4/latest.json for received data. Restrict UDP firewall access to the VM/network. The separately maintained dashboard is not part of this module. Determine the host address from the actual VM network configuration; do not copy an address from another development machine. QEMU user-mode networking commonly uses 10.0.2.2 as the guest-to-host gateway, but pass it only when that is the actual network mode.
On three QNX guest terminals, deploy and start the broker, sensor, and client:
```sh
/tmp/ipc_security_broker
# Terminal 2:
/tmp/sensor_node
# Terminal 3:
/tmp/telemetry_genai_client --host <HOST_IP_REACHABLE_FROM_QNX_GUEST> --port 5005
```
Set `--host` to an address verified for the actual guest network. Use `10.0.2.2` only for QEMU user-mode networking when confirmed. Stop via SIGINT/SIGTERM. Confirm actual FIFO policy and priorities, registration, 15-room telemetry, JSON packets received, and graceful exit. Test broker/client loss on an isolated target; preserve request sequence across reconnects; after restarting the client against the same broker choose --first-seq using broker logs. No other client test may share CLIENT_ID concurrently.
Enable --cpu-load only for bounded experiments; compare equivalent target configurations and collect actuator/sensor timing evidence, not just CPU logs. --contention-test demonstrates circular-wait risk without deliberately hanging production threads. Actual shared-state race/inversion A/B/C experiments remain team work.
The final integration branch includes Member 2 relay outputs; after verifying them on QNX, validate lamp rating and run --relay-ready --lamp-w <agreed watts>. Do not interpret the current sensor's zero relay placeholders as energy savings.
Optional: start a local Ollama model and run python host\receiver.py --ollama-model <installed-model>. No API key required, no remote AI calls. If GenAI is unavailable, the receiver continues saving telemetry and reports the error in the summary field.

## Verification status (checked 2026-12-11)

### Build
- QNX SDP 8.0 and the `gcc_ntox86_64` toolchain were found in the development environment at `D:\1111234`.
- The current `make telemetry_genai_client analytics_test analytics_fault_test` attempt stopped before source compilation: the sandbox could not launch the `mkdir -p` recipe. A direct `qcc` retry also stopped while creating its temporary directory. No source-level compiler diagnostics were produced, and no binaries were generated by this attempt.
- Earlier handoff notes reported successful cross-compilation, but that result was not reproduced in the current checkout. Do not treat this attempt as a passing build.

### Runtime
- Pending: QNX runtime tests, broker/client/host UDP integration, scheduling and bounded-load measurements, disconnect/reconnect checks, and profiler evidence. The actual QNX VM configuration and address must be identified from the target environment; no other development machine's address is valid for this run.
- The Python UDP receiver and optional local GenAI module have not been run in this verification. At the time of checking, `py -0p` reported no installed Python interpreter.
- No runtime pass, measured timing result, or physical energy-saving result is claimed. Actual relay states and whole-system Run A/B/C remain dependent on the other module integration.

## Host snapshot interface
The receiver writes results/member4/latest.json using atomic replacement. Fields: telemetry (broker-derived summary object), received_at_unix (host wall-clock seconds or null before first packet), summary (GenAI status/text). The UI can read this file without opening the UDP port. Use --snapshot to choose a shared file path. Web UI is outside this package.

## Final integration changes
See docs/phase2_compatibility.md for the 600x time compression, coverage fields, provisional 3-second freshness rule, bounded --load-cycles option and coordinated experiments. The historical verification status above applies to the earlier Member 4 checkout; the final branch now cross-builds all targets. Runtime tests remain pending.

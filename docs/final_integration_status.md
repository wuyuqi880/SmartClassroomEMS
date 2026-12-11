# Final integration status — 2026-12-11

Integration branch: integration/final-system. All original member histories preserved.
- Latest Member 2 commit c233618 included alongside invalid-room fix 5ef6e46.
- Preserved sensor adapter, watchdog lifecycle and scheduling APIs, all three actuator regression/integration tests, standalone harness, and original experimental files.
- Conflict decision: retain latest actuator fail-closed behavior for nonzero reserved bits (undefined bits must be zero in existing handoff), zero timestamp and mismatched sequence markers. Use shared validity-bit definition. Older validity test now explicitly expects fail-closed for undefined bits; both original test histories remain intact.
- Fetch test accepts --first-seq N; broker replay validation and wire protocol unchanged. Use fresh isolated broker or correct source-3 sequence, never two source-3 clients concurrently.
- Root Makefile builds 17 QNX targets, including three production processes, 13 tests, and standalone actuator_demo. QNX SDP 8.0 cross-build with -Wall -Wextra succeeded without diagnostics at 2b93be0; build/phase2_build.log is local build evidence. VS Code launch configurations were added; deployment itself is not verified.
- No new QNX runtime tests in this integration session.

## Recalculation of Member 2's uploaded historical CSVs
These are standalone harness results, not measurements of the merged three-process system.

| Directory | Actuator jobs | Mean response ms | Max response ms | Max observed execution ms | Misses (20 ms) | Torn records |
|---|---:|---:|---:|---:|---:|---:|
| runB_corrected | 720 | 86.034686 | 197.117 | 0.117 | 411 | 0 |
| runC | 720 | 2.951685 | 7.514 | 0.081 | 0 | 0 |
| delay_corrected | 200 | 0.335500 | 60.376 | 0.072 | 1 | 0 |

Watchdog: Run B 2883 rows, max response 444.944 ms, max execution 0.857 ms, 11 responses >50 ms; Run C 2883 rows, max response 28.015 ms, max execution 0.878 ms, no responses >50 ms; delay 403 rows, max response 11.521 ms, max execution 0.064 ms. Original Run C console is empty; do not infer watchdog alarm count from that file. Original CSVs and archive are kept unchanged.

## Remaining integration work
- Align sensor/publisher scheduling and actual task periods with report, and unify the simulation clock and energy model; current analytics uses wall-clock fixed schedule and uncompressed energy intervals.
- Confirm lamp wattage, explicit stale-age policy, and room sequence semantics with actual data. Latest actuator handles invalid bit and zero timestamp, not an independently checked elapsed-age limit.
- Plan controlled Run A/B/C tests without conflating separate sensor history and actuator snapshot locks. Historical standalone B/C results do not prove integrated A/B/C.
- Verify QNX target and one-vCPU experiment configuration, host Python installation, UDP destination and firewall. Run all applicable tests on QNX with fresh broker between isolated scenarios; collect actual logs and screenshots.
- Test dashboard/receiver, shutdown, reconnect, and full-system timings. GenAI is optional in the revised architecture.
- Update report only from real observations; no new runtime, trace, energy saving or deadline guarantee is claimed here.

## Follow-up compatibility changes
See [Phase 2 compatibility and experiment configuration](phase2_compatibility.md) for the subsequent clock, scheduling, publisher, freshness and experiment changes. Earlier pending bullets describe the state before that update.

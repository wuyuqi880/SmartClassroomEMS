# Phase 5 final real-time verification — 2026-12-11

Source commit 279366e; QNX SDP 8.0 x86_64, VMware NAT, 1 vCPU and 1023 MB reported guest memory. Production source and Git branches unchanged. All experiment programs deployed via existing qconn service and verified byte-for-byte. Sensor inputs are synthetic; actuation is software-in-the-loop. No claim about physical equipment.

## Regression tests (build/phase5_regression_20261211_203108)
All 15 scenarios exited 0. Includes 13 test binaries plus analytics --contention-test and actuator_demo --selftest. Fresh broker for each isolated IPC scenario. Actuation rule 6/6, IPC status cases 8/8, event checks 4/4, 100/100 IPC data-ready notifications; standalone RTT mean 0.039440 ms, max 0.069045 ms. Invalid, stale, future, mismatched markers, reserved bits, recovery, actual relay handoff and broker round-trip verified. Actuator integration test injected 60 ms delay, watchdog reported pending 39.8 ms and broker counted one alarm. Sensor anomaly injection counted one anomaly. Wrong token, wrong CRC and replay rejected independently by two suites. Isolated SIGKILL subscriber test passed, with cleared subscription and later valid telemetry accepted. Exact detection latency not instrumented. Circular-wait risk was detected by trylock, not a deliberately hung production process.

## New integrated experiments (build/phase5_experiments_20261211_212030)
Each A/B/C comparison is a 30-second exploratory run, not the historical 144-second standalone harness. A and A-control compare the sensor history lock; B/C compare the actuator state lock, with the same 10 ms injected publisher hold and bounded priority-30 load. The B/C load worker was verified as FIFO 30; exact overlap with every high-priority release was not instrumented.

| Metric | A sensor no lock | A sensor PI | B sem + load | C PI + load | Normal day (152 s) |
|---|---:|---:|---:|---:|---:|
| Actuator jobs | 298 | 298 | 298 | 298 | 1518 |
| Mean actuator response ms | .017624 | .016718 | .015077 | .010201 | .013407 |
| Max actuator response ms | .084 | .057 | .268 | .027 | .051 |
| Deadline misses / torn records | 0/0 | 0/0 | 0/0 | 0/0 | 0/0 |
| Max sensor inter-sample absolute jitter ms | 1.498 | 1.487 | 111.578 | 111.687 | 24.346 |
| Watchdog max response ms | 2.468 | 9.964 | 2.044 | 2.514 | 25.397 |
| Watchdog responses >50 ms | 0 | 0 | 0 | 0 | 0 |
| Publisher RTT samples | 59 | 59 | 59 | 59 | 303 |
| Mean publisher RTT ms | .210131 | .160971 | .111194 | .095324 | .134816 |
| Max publisher RTT ms | .301712 | .395405 | .239931 | .185625 | .362450 |
| UDP received/sent | 6/6 | 6/6 | 6/6 | 6/6 | 30/30 |

All 15 production-process exits across five runs were zero. Full-day normal broker accepted 608 requests, delivered 303 events with zero delivery errors. Sensor day interval mean 100.000 ms across 1519 samples per building; maximum jitter 24.346 ms. Inter-sample jitter is not the same as release-to-completion time. Sensor jitter target of 1 ms not met. New B/C did not reproduce actuator deadline misses; their measured response starts at snapshot handoff, not sensor release. Both are short runs. Do not merge these results with standalone B/C or claim all tasks schedulable. Phase 4 separately observed a 71.108 ms watchdog response, retained in that evidence.

## Controlled race reproduction
20-second integrated runs with equal 2 ms incomplete-write gaps (build/phase5_controlled_runs_20261211_212537) yielded zero torn records in both variants. Keep both results.
A separate deterministic test-only source copy (build/phase5_controlled_race) posts a semaphore immediately after writing the odd begin marker for room 1 and sleeps for 100 ms to make the read overlap explicit. Both variants use the same instrumentation; ordinary production sources remain untouched. The no-lock reader observed begin=3/end=2, retained 28 C, and the actual actuator forced lamp=0, AC=0. The PI reader waited 101.481 ms under the artificial gap, observed begin=end=4, 30 C, lamp=1, AC=1. Both test exits zero. Demonstrates incomplete snapshot visibility and mitigation, not a naturally observed race frequency or unsafe output. Test source, patches, build logs and results included; the deliberate wait is not normal latency.

## Full simulated day
At first analytics sample >=1440 simulated minutes (1440.001), valid rooms=15, coverage=86400.06 simulated seconds, estimated occupancy-based energy=50.62238222 kWh, fixed-time energy=66.67726928 kWh, model difference=24.079%. Uses 600x simulated clock, provisional 40 W lamp, 80 W/degree positive cooling delta, weekday 07:00–18:00 reference. Random synthetic occupancy and temperature, zero-order-hold integration. Not validated real energy savings or a reproduction of the paper. Final 152-second run continues beyond one day, so report the 1440.001-minute sample, not its last row. Separate analytics_test verifies 15 x 600 W = 9000 W for an artificial constant input and clock boundary math; an independent exact one-room-day end-to-end comparison was not measured.

## Live disconnect and recovery (build/phase5_disconnect_20261211_212821)
Run C-style PI with bounded load. Analytics SIGKILL exit 137, broker logged subscription cleared=1. Sensor still running with eight threads after kill. Restart with controlled first sequence 1000 (above prior test sequence), event registration accepted, UDP resumed. All remaining processes exited zero. 248 actuator jobs, zero deadline misses/torn records, max response .037 ms; 3 host packets in total. Analytics restart resets its own simulated energy accumulator; do not combine pre/post restart kWh as one day. Broker accepted 96, delivered 43, no delivery errors, three disconnects. No weakening of replay protection.

## Historical standalone evidence
Run B and C: 720 releases each, 411 vs 0 misses, max response 197.117 vs 7.514 ms; independent of new integrated runs. Figure 2 generated from exact original runB_corrected/actuator.csv and runC/actuator.csv. Do not infer Run C watchdog alarm count from empty historical console file. Historical delay test 60.376 ms and one miss retained.

## Remaining limitations for report
- No kernel .kev trace collected; analysis uses high-resolution CLOCK_MONOTONIC application timing, not a verified System Profiler scheduling timeline.
- Exact per-fault detection latency, lost/duplicated ring entries, wrong-actuation rates, complete per-task execution/response-time metrics and repeated full-duration integrated B/C trials not measured. Mark unavailable rather than fabricate. Sensor inter-sample jitter exceeded target; explain this limitation.
- GenAI optional local model not exercised. Dashboard received actual QNX data in Phase 4; visual refinement belongs to Phase 6.
- At the time of the experiment, production source and original member branches were unchanged. Full raw evidence is supplied separately in the course delivery archive. Paths under build/ refer to that archive, not tracked files.
